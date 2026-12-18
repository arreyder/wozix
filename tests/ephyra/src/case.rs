//! Generated case type, generator, shrinker, and mutator for the
//! COPYIN/COPYOUT + LSEG2 vertical slice (plan §4).
//!
//! Axes mirror the hand-enumerated space of `scripts/test-copyin.py` and
//! `scripts/test-copyout.py`: length, source/destination alignment offsets,
//! LC card state, RamWorks bank, IRQ injection cycle, and the data seed.
//! Chunking (COPYIN calls of at most 255 bytes, as the bank stubs issue
//! them) is derived in the driver, never generated.


// ---- slice prefix/tag registry (A2-1669; A2-1655 feedback) ----------------
// Short type/function names and audit tags must be unique per slice, or the
// next slice fails with duplicate items in this file (`pnc` in A2-1628 and
// `wsp` in A2-1655 each collided with an existing slice and cost a rebuild).
// Check this list before claiming a prefix and add the new row here:
//   pnc -> pdos_neg_cache_contract          (A2-1568; process_nice uses Nic*)
//   nic -> process_nice_contract
//   urp -> userland_polish_contract
//   tzn -> timezone_parser_and_consumers_contract
//   hsm -> coproc_offload_hotspot_map_contract
//   tsw -> time_cmd_and_offload_switch_contract
//   wsv -> wpu_mmio_and_svc_offload_contract
//   wsp -> wpu_rp2350_bsp_contract          (A2-1561)
//   uov -> wpu_pqc_uov_verify_contract
//   e2e -> wpu_e2e_predictive_offload_contract
// --------------------------------------------------------------------------

use ephyra::{GenExt, Source};
use serde::{Deserialize, Serialize};
use std::ops::ControlFlow;

pub const BASE_SHA: &str = "03b763c61e296c1c0bdcaf346f2db3704a5382a5";
pub const EPHYRA_REV: &str = "d39a4cfd46596fa921cd5526084b44ca78187368";
/// MAME-qualified DUT (A2-1125): the unified `a2-1114` tree at `c6956ef`.
/// Slices resolve its read-only `build/direct` blobs when present.
pub const DUT_TREE: &str = "a2-1114";
pub const DUT_SHA: &str = "c6956ef4aa2b1028784f09f1d932092ea1a9c14b";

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

/// Edge-biased COPYIN/COPYOUT generator (A2-1135): same case space and
/// shrinker/mutator as `copy_gen`, but stratified over the layout edges
/// (chunk boundaries 0/1/254/255/256/511/600, page-edge offsets) and --
/// for COPYIN -- over IRQ injection *inside* the fixture's execution
/// window (derived from the length, not from a blind 1..4000 draw), so
/// the guest's IRQ handler and its bank-qualified code pages are reached
/// at a fixed case budget.
fn gen_direction_edge(g: &mut Source, direction: Direction) -> CopyCase {
    let lengths: &[u16] = if direction == Direction::CopyIn {
        &[0, 1, 2, 31, 32, 33, 254, 255, 256, 257, 510, 511, 600]
    } else {
        &[0, 1, 2, 31, 32, 33, 254, 255]
    };
    let length = if g.bool_with(0.85) {
        *g.pick(lengths)
    } else {
        g.int(0..=CopyCase::max_length(direction))
    };
    let card_state = if direction == Direction::CopyIn {
        match g.int(0u8..=9) {
            0..=3 => CardState::Ram1,
            4..=6 => CardState::Ram2,
            _ => CardState::Rom,
        }
    } else {
        CardState::Ram1
    };
    let offs: &[u8] = &[0, 1, 127, 128, 254, 255];
    let src_offset = if g.bool_with(0.6) { *g.pick(offs) } else { g.int(0u8..=255) };
    let dst_offset = if g.bool_with(0.6) { *g.pick(offs) } else { g.int(0u8..=255) };
    let bank = if g.bool_with(0.6) { 3 } else { *g.pick(&[1u8, 2, 4, 7]) };
    // The COPYIN stub emits one 27-byte call sequence per 255-byte chunk
    // after a ~40-cycle prologue; the LC routine costs ~12 cycles/byte.
    // Aim inside that span instead of drawing 1..4000 uniformly.
    let irq_at_cycle = if direction == Direction::CopyIn && g.bool_with(0.7) {
        let chunks = (length as u32 / 255) + 1;
        let est = 60 + 27 * chunks + 12 * length as u32;
        let at = if g.bool_with(0.5) {
            est * *g.pick(&[15u32, 30, 50, 75, 95]) / 100
        } else {
            *g.pick(&[1u32, 8, 16, 64, 256])
        };
        Some(at.clamp(1, 4000))
    } else {
        None
    };
    CopyCase {
        direction,
        length,
        src_offset,
        dst_offset,
        card_state,
        bank,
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

/// Edge-biased variant of [`copy_gen`] used by the A2-1135 guest
/// coverage pass (`guestcov`), sharing the same shrinker and mutation.
pub fn copy_edge_gen(direction: Direction) -> impl ephyra::Gen<Value = CopyCase> {
    (move |g: &mut Source| gen_direction_edge(g, direction))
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

/// LC Bank-1 `B1_CALL` slice case (A2-1092): the `check-direct-bank1.py`
/// fixture axes — the OFT type byte `b1_fdstat` returns for fd 1, `dup2`'s
/// newfd (the fixture exercises the ERR_INVAL path at newfd ≥ 8), and the
/// IRQ injection offset within the last 900 cycles of the fixture run
/// (the driver converts it to an absolute cycle from a baseline run).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct B1Case {
    pub oft_type: u8,
    pub newfd: u8,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub irq_offset: Option<u32>,
}

impl B1Case {
    pub fn in_support(&self) -> bool {
        self.newfd >= 8 && self.irq_offset.map_or(true, |o| o <= 880)
    }

    /// Strictly-decreasing measure for the shrinker (minimal case = 0:
    /// oft_type 3, newfd 8, no IRQ — the Python fixture's fixed inputs).
    pub fn size(&self) -> u64 {
        (self.oft_type as i64 - 3).unsigned_abs()
            + (self.newfd as u64 - 8)
            + if self.irq_offset.is_some() { 16 } else { 0 }
            + self.irq_offset.map_or(0, |o| o as u64 / 64)
    }
}

/// Edge-biased Bank-1 generator (A2-1135): same fixture axes as
/// `gen_b1`, but it targets the fixture's protected call window -- the
/// island call sits in the last 900 cycles, so offsets are drawn from a
/// dense lattice across that window instead of uniformly over the whole
/// 0..880 sweep. That raises the fraction of injected IRQs that are
/// actually delivered inside the window (each delivery is a distinct
/// guest IRQ-window class) at an identical case budget.
fn gen_b1_edge(g: &mut Source) -> B1Case {
    let oft_type = if g.bool_with(0.6) {
        *g.pick(&[0u8, 1, 2, 3, 4, 0x7F, 0x80, 0xFF])
    } else {
        g.int(0u8..=255)
    };
    let newfd = if g.bool_with(0.6) {
        *g.pick(&[8u8, 9, 15, 16, 127, 255])
    } else {
        g.int(8u8..=255)
    };
    let irq_offset = if g.bool_with(0.85) {
        static LATTICE: [u32; 21] = [
            448, 464, 480, 496, 512, 528, 544, 560, 576, 592, 608, 624, 640, 672,
            704, 736, 768, 800, 832, 864, 880,
        ];
        Some(*g.pick(&LATTICE))
    } else {
        None
    };
    B1Case { oft_type, newfd, irq_offset }
}

fn gen_b1(g: &mut Source) -> B1Case {
    let oft_type = if g.bool_with(0.3) {
        *g.pick(&[0u8, 1, 2, 3, 4, 0x7F, 0x80, 0xFF])
    } else {
        g.int(0u8..=255)
    };
    let newfd = if g.bool_with(0.3) {
        *g.pick(&[8u8, 9, 255])
    } else {
        g.int(8u8..=255)
    };
    let irq_offset = if g.bool_with(0.75) { Some(g.int(0u32..=880)) } else { None };
    B1Case { oft_type, newfd, irq_offset }
}

/// One-step shrinker only (see `shrink_case`): Ephyra's verifier collects
/// every visited candidate, so recursion here grows without bound.
fn shrink_b1(c: &B1Case, visitor: &mut dyn FnMut(B1Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: B1Case, visitor: &mut dyn FnMut(B1Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.oft_type != 3 {
        try_visit(B1Case { oft_type: 3, ..c.clone() }, visitor)?;
    }
    if c.newfd != 8 {
        try_visit(B1Case { newfd: 8, ..c.clone() }, visitor)?;
    }
    if c.irq_offset.is_some() {
        try_visit(B1Case { irq_offset: None, ..c.clone() }, visitor)?;
    }
    if c.irq_offset.map_or(false, |o| o != 0) {
        try_visit(B1Case { irq_offset: Some(0), ..c.clone() }, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_b1(c: &B1Case, g: &mut Source) -> B1Case {
    let mut m = c.clone();
    match g.int(0u8..=2) {
        0 => m.oft_type = g.int(0u8..=255),
        1 => m.newfd = g.int(8u8..=255),
        _ => {
            m.irq_offset = if g.bool() { Some(g.int(0u32..=880)) } else { None };
        }
    }
    m
}

/// Generator for the Bank-1 slice, with shrinker and mutator attached.
pub fn b1_gen() -> impl ephyra::Gen<Value = B1Case> {
    gen_b1.with_shrink(shrink_b1).with_mutate(mutate_b1).boxed()
}

/// Edge-biased variant of [`b1_gen`] (A2-1135 guest coverage), sharing
/// the same shrinker and mutation.
pub fn b1_edge_gen() -> impl ephyra::Gen<Value = B1Case> {
    gen_b1_edge.with_shrink(shrink_b1).with_mutate(mutate_b1).boxed()
}

/// Typed-C AST case (A2-1137, deepened by A2-1143, ROCK-P2a `#6`): four
/// typed variables (i8/u8/i16/u16), one `u8 a[4]`, one
/// `struct { i16 y; u8 z; }`, and a `u8 *p` alias; expressions cover
/// add/sub/mul, bitwise and/or/xor, left/logical-right shifts, negate,
/// unsigned compare and constant/variable array indexing; statements are
/// typed assignments, if/branch trees and bounded (possibly nested)
/// loops. Compiled by host gcc and LLVM-MOS (mos-sim) and checked against
/// the Rust interpreter.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum CTy {
    I8,
    U8,
    I16,
    U16,
}

impl CTy {
    pub fn c(self) -> &'static str {
        match self {
            CTy::I8 => "int8_t",
            CTy::U8 => "uint8_t",
            CTy::I16 => "int16_t",
            CTy::U16 => "uint16_t",
        }
    }
    pub fn wrap(self, v: i32) -> i32 {
        match self {
            CTy::I8 => (v as i8) as i32,
            CTy::U8 => (v as u8) as i32,
            CTy::I16 => (v as i16) as i32,
            CTy::U16 => (v as u16) as i32,
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "e", rename_all = "snake_case")]
pub enum CExpr {
    Var { v: u8 },
    Const { c: i16 },
    Add { a: Box<CExpr>, b: Box<CExpr> },
    Sub { a: Box<CExpr>, b: Box<CExpr> },
    Mul { a: Box<CExpr>, b: Box<CExpr> },
    And { a: Box<CExpr>, b: Box<CExpr> },
    Or { a: Box<CExpr>, b: Box<CExpr> },
    Xor { a: Box<CExpr>, b: Box<CExpr> },
    Shl { a: Box<CExpr>, n: u8 },
    Rsh { a: Box<CExpr>, n: u8 },
    Neg { a: Box<CExpr> },
    Lt { a: Box<CExpr>, b: Box<CExpr> },
    Array { i: u8 },
    ArrayV { i: Box<CExpr> },
    FieldY,
    FieldZ,
    Deref,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "s", rename_all = "snake_case")]
pub enum CStmt {
    Set { v: u8, e: CExpr },
    Store { i: u8, e: CExpr },
    StoreV { i: CExpr, e: CExpr },
    StoreP { e: CExpr },
    SetFieldY { e: CExpr },
    SetFieldZ { e: CExpr },
    If { cond: CExpr, t: Vec<CStmt>, e: Vec<CStmt> },
    Loop { n: u8, body: Vec<CStmt> },
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CompCase {
    pub types: [CTy; 4],
    pub body: Vec<CStmt>,
}

pub const COMP_MAX_STMTS: usize = 12;

fn expr_size(e: &CExpr) -> u64 {
    match e {
        CExpr::Var { v } => 1 + *v as u64,
        CExpr::Const { c } => 1 + (*c as i64).unsigned_abs().min(64),
        CExpr::Add { a, b } | CExpr::Sub { a, b } | CExpr::Mul { a, b }
        | CExpr::And { a, b } | CExpr::Or { a, b } | CExpr::Xor { a, b }
        | CExpr::Lt { a, b } => 4 + expr_size(a) + expr_size(b),
        CExpr::Shl { a, .. } | CExpr::Rsh { a, .. } => 2 + expr_size(a),
        CExpr::Neg { a } => 2 + expr_size(a),
        CExpr::Array { i } => 1 + *i as u64,
        CExpr::ArrayV { i } => 2 + expr_size(i),
        CExpr::FieldY | CExpr::FieldZ | CExpr::Deref => 1,
    }
}

fn stmts_size(body: &[CStmt]) -> u64 {
    body.iter()
        .map(|s| match s {
            CStmt::Set { v, e } => 3 + *v as u64 + expr_size(e),
            CStmt::Store { i, e } => 3 + *i as u64 + expr_size(e),
            CStmt::StoreV { i, e } => 3 + expr_size(i) + expr_size(e),
            CStmt::StoreP { e } => 3 + expr_size(e),
            CStmt::SetFieldY { e } | CStmt::SetFieldZ { e } => 3 + expr_size(e),
            CStmt::If { cond, t, e } => 5 + expr_size(cond) + stmts_size(t) + stmts_size(e),
            CStmt::Loop { n, body } => 4 + *n as u64 + stmts_size(body),
        })
        .sum()
}

impl CompCase {
    pub fn in_support(&self) -> bool {
        self.body.len() <= COMP_MAX_STMTS && stmts_size(&self.body) < 100_000
    }
    pub fn size(&self) -> u64 {
        self.body.len() as u64 * 1000 + stmts_size(&self.body)
    }
    /// Every generated case injects a wide arithmetic site at index 0.
    pub fn has_wide_op(&self) -> bool {
        true
    }
}

fn gen_cexpr(g: &mut Source, depth: u8) -> CExpr {
    if depth == 0 || g.bool_with(0.45) {
        return match g.int(0u8..=8) {
            0 => CExpr::Var { v: g.int(0u8..=3) },
            1 => CExpr::Array { i: g.int(0u8..=3) },
            2 => CExpr::ArrayV { i: Box::new(CExpr::Var { v: g.int(0u8..=3) }) },
            3 => CExpr::FieldY,
            4 => CExpr::FieldZ,
            5 => CExpr::Deref,
            _ => CExpr::Const { c: *g.pick(&[-128i16, -1, 0, 1, 7, 100, 255, 1000, -300]) },
        };
    }
    match g.int(0u8..=11) {
        0 => CExpr::Add { a: Box::new(gen_cexpr(g, depth - 1)), b: Box::new(gen_cexpr(g, depth - 1)) },
        1 => CExpr::Sub { a: Box::new(gen_cexpr(g, depth - 1)), b: Box::new(gen_cexpr(g, depth - 1)) },
        2 => CExpr::Mul { a: Box::new(gen_cexpr(g, depth - 1)), b: Box::new(gen_cexpr(g, depth - 1)) },
        3 => CExpr::And { a: Box::new(gen_cexpr(g, depth - 1)), b: Box::new(gen_cexpr(g, depth - 1)) },
        4 => CExpr::Or { a: Box::new(gen_cexpr(g, depth - 1)), b: Box::new(gen_cexpr(g, depth - 1)) },
        5 => CExpr::Xor { a: Box::new(gen_cexpr(g, depth - 1)), b: Box::new(gen_cexpr(g, depth - 1)) },
        6 => CExpr::Shl { a: Box::new(gen_cexpr(g, depth - 1)), n: g.int(0u8..=3) },
        7 => CExpr::Rsh { a: Box::new(gen_cexpr(g, depth - 1)), n: g.int(0u8..=7) },
        8 => CExpr::Neg { a: Box::new(gen_cexpr(g, depth - 1)) },
        9 => CExpr::Lt { a: Box::new(gen_cexpr(g, depth - 1)), b: Box::new(gen_cexpr(g, depth - 1)) },
        10 => CExpr::ArrayV { i: Box::new(gen_cexpr(g, depth - 1)) },
        _ => CExpr::Add {
            a: Box::new(CExpr::Var { v: 2 }),
            b: Box::new(CExpr::Const { c: *g.pick(&[1i16, 300, -2, 1000]) }),
        },
    }
}

fn gen_cstmt(g: &mut Source) -> CStmt {
    gen_cstmt_depth(g, 1)
}

/// `depth` bounds nested control flow: 1 generates if/loop bodies from
/// depth-0 statements, so the AST stays finite and shrinkable.
fn gen_cstmt_depth(g: &mut Source, depth: u8) -> CStmt {
    match g.int(0u8..=11) {
        0..=3 => CStmt::Set { v: g.int(0u8..=3), e: gen_cexpr(g, 2) },
        4 => CStmt::Store { i: g.int(0u8..=3), e: gen_cexpr(g, 1) },
        5 => CStmt::StoreV { i: gen_cexpr(g, 1), e: gen_cexpr(g, 1) },
        6 => CStmt::StoreP { e: gen_cexpr(g, 1) },
        7 => CStmt::SetFieldY { e: gen_cexpr(g, 1) },
        8 => CStmt::SetFieldZ { e: gen_cexpr(g, 1) },
        9 if depth > 0 => CStmt::If {
            cond: gen_cexpr(g, 2),
            t: (0..g.int(1u8..=2)).map(|_| gen_cstmt_depth(g, depth - 1)).collect(),
            e: (0..g.int(1u8..=2)).map(|_| gen_cstmt_depth(g, depth - 1)).collect(),
        },
        10 if depth > 0 => CStmt::Loop {
            n: g.int(1u8..=4),
            body: (0..g.int(1u8..=2)).map(|_| gen_cstmt_depth(g, depth - 1)).collect(),
        },
        _ => CStmt::Set { v: g.int(0u8..=3), e: gen_cexpr(g, 3) },
    }
}

fn gen_comp(g: &mut Source) -> CompCase {
    let types = std::array::from_fn(|i| {
        if i == 2 {
            // One guaranteed 16-bit result type keeps the wide site (and
            // the 8-bit-truncating ABI mutation) reachable.
            match g.int(0u8..=1) {
                0 => CTy::I16,
                _ => CTy::U16,
            }
        } else {
            match g.int(0u8..=3) {
                0 => CTy::I8,
                1 => CTy::U8,
                2 => CTy::I16,
                _ => CTy::U16,
            }
        }
    });
    let n = if g.bool_with(0.4) {
        *g.pick(&[1usize, 2, 3, 4, 6])
    } else {
        g.int(1usize..=COMP_MAX_STMTS)
    };
    let mut body: Vec<CStmt> = (0..n).map(|_| gen_cstmt(g)).collect();
    // Guarantee a wide arithmetic site for the ABI mutation.
    body.insert(
        0,
        CStmt::Set {
            v: 2,
            e: CExpr::Add { a: Box::new(CExpr::Var { v: 0 }), b: Box::new(CExpr::Const { c: 1000 }) },
        },
    );
    CompCase { types, body }
}

/// Smaller replacements for one expression: operands replace binary
/// nodes, shift counts drop to zero, negate/index collapse to their
/// operand, comparisons to a constant.
fn expr_shrink_candidates(e: &CExpr) -> Vec<CExpr> {
    let mut out = Vec::new();
    match e {
        CExpr::Add { a, b } | CExpr::Sub { a, b } | CExpr::Mul { a, b }
        | CExpr::And { a, b } | CExpr::Or { a, b } | CExpr::Xor { a, b }
        | CExpr::Lt { a, b } => {
            out.push((**a).clone());
            out.push((**b).clone());
            out.push(CExpr::Const { c: 0 });
        }
        CExpr::Shl { a, n } => {
            out.push((**a).clone());
            if *n != 0 {
                out.push(CExpr::Shl { a: a.clone(), n: 0 });
            }
        }
        CExpr::Rsh { a, n } => {
            out.push((**a).clone());
            if *n != 0 {
                out.push(CExpr::Rsh { a: a.clone(), n: 0 });
            }
        }
        CExpr::Neg { a } => out.push((**a).clone()),
        CExpr::ArrayV { i } => {
            out.push((**i).clone());
            out.push(CExpr::Const { c: 0 });
        }
        CExpr::Var { .. } | CExpr::Const { .. } | CExpr::Array { .. }
        | CExpr::FieldY | CExpr::FieldZ | CExpr::Deref => {}
    }
    out
}

/// Smaller replacements for one statement: expression rewrites plus
/// branch/loop truncations. `try_visit` keeps the overall size strictly
/// decreasing, so this list may over-approximate.
fn stmt_shrink_candidates(s: &CStmt) -> Vec<CStmt> {
    let mut out = Vec::new();
    match s {
        CStmt::Set { v, e } => {
            out.push(CStmt::Set { v: *v, e: CExpr::Const { c: 0 } });
            for c in expr_shrink_candidates(e) {
                out.push(CStmt::Set { v: *v, e: c });
            }
        }
        CStmt::Store { i, e } => {
            out.push(CStmt::Store { i: *i, e: CExpr::Const { c: 0 } });
            for c in expr_shrink_candidates(e) {
                out.push(CStmt::Store { i: *i, e: c });
            }
        }
        CStmt::StoreV { i, e } => {
            out.push(CStmt::StoreV { i: CExpr::Const { c: 0 }, e: CExpr::Const { c: 0 } });
            for c in expr_shrink_candidates(i) {
                out.push(CStmt::StoreV { i: c, e: e.clone() });
            }
            for c in expr_shrink_candidates(e) {
                out.push(CStmt::StoreV { i: i.clone(), e: c });
            }
        }
        CStmt::StoreP { e } => {
            out.push(CStmt::StoreP { e: CExpr::Const { c: 0 } });
            for c in expr_shrink_candidates(e) {
                out.push(CStmt::StoreP { e: c });
            }
        }
        CStmt::SetFieldY { e } => {
            out.push(CStmt::SetFieldY { e: CExpr::Const { c: 0 } });
            for c in expr_shrink_candidates(e) {
                out.push(CStmt::SetFieldY { e: c });
            }
        }
        CStmt::SetFieldZ { e } => {
            out.push(CStmt::SetFieldZ { e: CExpr::Const { c: 0 } });
            for c in expr_shrink_candidates(e) {
                out.push(CStmt::SetFieldZ { e: c });
            }
        }
        CStmt::If { cond, t, e } => {
            out.push(CStmt::Set { v: 1, e: cond.clone() });
            out.push(CStmt::If { cond: CExpr::Const { c: 0 }, t: t.clone(), e: e.clone() });
            if !t.is_empty() {
                out.push(CStmt::If { cond: cond.clone(), t: vec![t[0].clone()], e: Vec::new() });
            }
            if !e.is_empty() {
                out.push(CStmt::If { cond: cond.clone(), t: Vec::new(), e: vec![e[0].clone()] });
            }
            for k in 1..t.len() {
                out.push(CStmt::If { cond: cond.clone(), t: t[..k].to_vec(), e: e.clone() });
            }
            for k in 1..e.len() {
                out.push(CStmt::If { cond: cond.clone(), t: t.clone(), e: e[..k].to_vec() });
            }
            for c in expr_shrink_candidates(cond) {
                out.push(CStmt::If { cond: c, t: t.clone(), e: e.clone() });
            }
        }
        CStmt::Loop { n, body } => {
            out.push(CStmt::Set { v: 2, e: CExpr::Const { c: 0 } });
            if *n > 1 {
                out.push(CStmt::Loop { n: 1, body: body.clone() });
            }
            if !body.is_empty() {
                out.push(CStmt::Loop { n: *n, body: vec![body[0].clone()] });
            }
            for k in 1..body.len() {
                out.push(CStmt::Loop { n: *n, body: body[..k].to_vec() });
            }
        }
    }
    out
}

fn shrink_comp(c: &CompCase, visitor: &mut dyn FnMut(CompCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: CompCase, visitor: &mut dyn FnMut(CompCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.body.len() {
        let mut body = c.body.clone();
        body.remove(i);
        try_visit(CompCase { types: c.types, body }, visitor)?;
    }
    for i in 0..c.body.len() {
        for cand in stmt_shrink_candidates(&c.body[i]) {
            let mut body = c.body.clone();
            body[i] = cand;
            try_visit(CompCase { types: c.types, body }, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_comp(c: &CompCase, g: &mut Source) -> CompCase {
    let mut m = c.clone();
    if m.body.is_empty() {
        m.body.push(CStmt::Set { v: 0, e: CExpr::Const { c: 1 } });
        return m;
    }
    let i = g.int(0u64..m.body.len() as u64) as usize;
    m.body[i] = match m.body[i].clone() {
        CStmt::Set { v, .. } => CStmt::Set { v, e: gen_cexpr(g, 1) },
        CStmt::Store { i, .. } => CStmt::Store { i, e: gen_cexpr(g, 1) },
        CStmt::StoreV { i, .. } => CStmt::StoreV { i, e: gen_cexpr(g, 1) },
        CStmt::StoreP { .. } => CStmt::StoreP { e: gen_cexpr(g, 1) },
        CStmt::SetFieldY { .. } => CStmt::SetFieldY { e: gen_cexpr(g, 1) },
        CStmt::SetFieldZ { .. } => CStmt::SetFieldZ { e: gen_cexpr(g, 1) },
        CStmt::If { cond: _, t, e } => CStmt::If { cond: gen_cexpr(g, 1), t, e },
        CStmt::Loop { n, body } => CStmt::Loop { n, body },
    };
    m
}

pub fn comp_gen() -> impl ephyra::Gen<Value = CompCase> {
    gen_comp.with_shrink(shrink_comp).with_mutate(mutate_comp).boxed()
}

/// Scheduler/process/pipe slice case (A2-1137, deepened by A2-1143 and
/// A2-1195, ROCK-P2b `#10`): a sequence of spawn/wait/wait-any/pipe/
/// dup/dup2/write/read/poll/close ops for the pure-Rust scheduler state
/// machine (`src/sched.rs`). FDs 3..=7 are the logical process table;
/// pipes are created in pairs (read, write) and `dup`/`dup2` share an
/// end, so the model covers exit codes (including wait-any reaping),
/// pipe capacity/fill, EAGAIN on non-blocking ends, EOF after the last
/// write ref closes, EPIPE after the last read ref closes, dup2's
/// overwritten-target refcount drop, poll readiness (POLLIN/POLLOUT/
/// POLLERR/POLLHUP), fd refcounts and closed-fd errors.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "op", rename_all = "snake_case")]
pub enum SchedOp {
    Spawn { child: u8, code: u8 },
    Wait { child: u8 },
    WaitAny,
    Pipe { cap: u8 },
    Dup { fd: u8 },
    /// `dup2(from, to)`: close `to` if open (dropping its reference) and
    /// make it a second alias of `from`'s end; returns `to`.
    Dup2 { from: u8, to: u8 },
    Write { fd: u8, byte: u8, nb: bool },
    Read { fd: u8, nb: bool },
    /// Readiness mask for one end (A2-1195).
    Poll { fd: u8 },
    Close { fd: u8 },
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SchedCase {
    pub ops: Vec<SchedOp>,
}

pub const SCHED_MAX_OPS: usize = 20;
pub const SCHED_MAX_CHILD: u8 = 3;

impl SchedCase {
    pub fn in_support(&self) -> bool {
        self.ops.len() <= SCHED_MAX_OPS
            && self.ops.iter().all(|op| match op {
                SchedOp::Spawn { child, .. } | SchedOp::Wait { child } => *child <= SCHED_MAX_CHILD,
                SchedOp::Pipe { cap } => (1..=8).contains(cap),
                SchedOp::Dup { fd } | SchedOp::Write { fd, .. }
                | SchedOp::Read { fd, .. } | SchedOp::Close { fd } | SchedOp::Poll { fd } => *fd <= 7,
                SchedOp::Dup2 { from, to } => *from <= 7 && *to <= 7,
                SchedOp::WaitAny => true,
            })
    }
    pub fn size(&self) -> u64 {
        let w = |op: &SchedOp| -> u64 {
            match op {
                SchedOp::Spawn { child, code } => 8 + *child as u64 + *code as u64,
                SchedOp::Wait { child } => 4 + *child as u64,
                SchedOp::WaitAny => 1,
                SchedOp::Pipe { cap } => 2 + *cap as u64,
                SchedOp::Dup { fd } => 2 + *fd as u64,
                SchedOp::Dup2 { from, to } => 3 + *from as u64 + *to as u64,
                SchedOp::Write { byte, nb, .. } => 3 + *byte as u64 + u64::from(*nb),
                SchedOp::Read { nb, .. } => 2 + u64::from(*nb),
                SchedOp::Poll { fd } => 2 + *fd as u64,
                SchedOp::Close { fd } => 1 + *fd as u64,
            }
        };
        self.ops.len() as u64 * 1000 + self.ops.iter().map(w).sum::<u64>()
    }
}

fn gen_sched_op(g: &mut Source) -> SchedOp {
    let fd = *g.pick(&[3u8, 4, 5, 6, 7]);
    let other = *g.pick(&[3u8, 4, 5, 6, 7]);
    match g.weighted(&[
        (2u32, 0), // spawn
        (2, 1),   // wait
        (2, 2),   // wait_any
        (3, 3),   // pipe
        (2, 4),   // dup
        (2, 5),   // dup2
        (3, 6),   // write
        (3, 7),   // read
        (2, 8),   // poll
        (2, 9),   // close
    ]) {
        0 => SchedOp::Spawn { child: g.int(0u8..=SCHED_MAX_CHILD), code: *g.pick(&[0u8, 1, 2, 3, 7, 42, 127, 255]) },
        1 => SchedOp::Wait { child: g.int(0u8..=SCHED_MAX_CHILD) },
        2 => SchedOp::WaitAny,
        3 => SchedOp::Pipe { cap: *g.pick(&[1u8, 2, 3, 4, 8]) },
        4 => SchedOp::Dup { fd },
        5 => SchedOp::Dup2 { from: fd, to: other },
        6 => SchedOp::Write { fd, byte: g.int(0u8..=255), nb: g.bool() },
        7 => SchedOp::Read { fd, nb: g.bool() },
        8 => SchedOp::Poll { fd },
        _ => SchedOp::Close { fd },
    }
}

fn gen_sched(g: &mut Source) -> SchedCase {
    let n = if g.bool_with(0.3) {
        *g.pick(&[0usize, 1, 2, 4, 8, 12, SCHED_MAX_OPS])
    } else {
        g.int(0usize..=SCHED_MAX_OPS)
    };
    SchedCase { ops: (0..n).map(|_| gen_sched_op(g)).collect() }
}

fn shrink_sched(c: &SchedCase, visitor: &mut dyn FnMut(SchedCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: SchedCase, visitor: &mut dyn FnMut(SchedCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.ops.len() {
        let mut ops = c.ops.clone();
        ops.remove(i);
        try_visit(SchedCase { ops }, visitor)?;
    }
    for i in 0..c.ops.len() {
        let mut v = c.clone();
        v.ops[i] = match v.ops[i] {
            SchedOp::Spawn { child, .. } => SchedOp::Spawn { child, code: 0 },
            SchedOp::Wait { child: _ } => SchedOp::Wait { child: 0 },
            SchedOp::WaitAny => SchedOp::WaitAny,
            SchedOp::Pipe { .. } => SchedOp::Pipe { cap: 1 },
            SchedOp::Dup { fd } => SchedOp::Dup { fd },
            SchedOp::Dup2 { from, to } => SchedOp::Dup2 { from, to },
            SchedOp::Write { fd, .. } => SchedOp::Write { fd, byte: 0, nb: false },
            SchedOp::Read { fd, .. } => SchedOp::Read { fd, nb: false },
            SchedOp::Poll { fd } => SchedOp::Poll { fd },
            SchedOp::Close { fd } => SchedOp::Close { fd },
        };
        try_visit(v, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_sched(c: &SchedCase, g: &mut Source) -> SchedCase {
    let mut m = c.clone();
    if m.ops.is_empty() {
        return m;
    }
    let i = g.int(0u64..m.ops.len() as u64) as usize;
    m.ops[i] = match m.ops[i] {
        SchedOp::Spawn { child, .. } => SchedOp::Spawn { child, code: *g.pick(&[0u8, 1, 2, 3, 7, 42, 127, 255]) },
        SchedOp::Wait { child } => SchedOp::Wait { child: g.int(0u8..=SCHED_MAX_CHILD).min(child) },
        SchedOp::WaitAny => SchedOp::WaitAny,
        SchedOp::Pipe { .. } => SchedOp::Pipe { cap: *g.pick(&[1u8, 2, 8]) },
        SchedOp::Dup { fd } => SchedOp::Dup { fd },
        SchedOp::Dup2 { .. } => SchedOp::Dup2 { from: g.int(3u8..=7), to: g.int(3u8..=7) },
        SchedOp::Write { fd, .. } => SchedOp::Write { fd, byte: g.int(0u8..=255), nb: g.bool() },
        SchedOp::Read { fd, .. } => SchedOp::Read { fd, nb: g.bool() },
        SchedOp::Poll { fd } => SchedOp::Poll { fd },
        SchedOp::Close { fd } => SchedOp::Close { fd },
    };
    m
}

pub fn sched_gen() -> impl ephyra::Gen<Value = SchedCase> {
    gen_sched.with_shrink(shrink_sched).with_mutate(mutate_sched).boxed()
}

/// Differential CRC slice case (A2-1093, ROCK-P2a `#6`): raw input bytes
/// fed to the guest harness on stdin. Lengths are edge-biased around the
/// sizes the lab's own CRC tests use (0, 1, powers/powers±1, frame caps).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DiffCase {
    pub data: Vec<u8>,
}

pub const DIFF_MAX_LEN: usize = 576; // SLIP_MAX_FRAME / guest buffer cap

impl DiffCase {
    pub fn in_support(&self) -> bool {
        self.data.len() <= DIFF_MAX_LEN
    }
    pub fn size(&self) -> u64 {
        self.data.len() as u64
    }
}

fn gen_diff(g: &mut Source) -> DiffCase {
    let len = if g.bool_with(0.35) {
        *g.pick(&[0usize, 1, 2, 3, 7, 8, 9, 15, 16, 31, 32, 33, 63, 64, 65, 255, 256, 257, 575, 576])
    } else {
        g.int(0usize..=DIFF_MAX_LEN)
    };
    let mode = g.int(0u8..=3);
    let data = (0..len)
        .map(|i| match mode {
            0 => 0,
            1 => 0xFF,
            2 => (i as u8).wrapping_mul(73).wrapping_add(37),
            _ => g.int(0u8..=255),
        })
        .collect();
    DiffCase { data }
}

/// One-step shrinker only (see `shrink_case`): prefix truncations.
fn shrink_diff(c: &DiffCase, visitor: &mut dyn FnMut(DiffCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: DiffCase, visitor: &mut dyn FnMut(DiffCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    let n = c.data.len();
    let mut lens = vec![0usize, 1, 2, n / 2, n.saturating_sub(1)];
    lens.retain(|&l| l <= n);
    lens.sort_unstable();
    lens.dedup();
    for l in lens {
        if l != n {
            try_visit(DiffCase { data: c.data[..l].to_vec() }, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_diff(c: &DiffCase, g: &mut Source) -> DiffCase {
    let mut m = c.clone();
    match g.int(0u8..=3) {
        0 => {
            let l = g.int(0usize..=DIFF_MAX_LEN);
            m.data.resize(l, 0);
        }
        1 if !m.data.is_empty() => {
            let i = g.int(0usize..m.data.len());
            m.data[i] = g.int(0u8..=255);
        }
        2 if !m.data.is_empty() => {
            let i = g.int(0usize..m.data.len());
            m.data[i] = *g.pick(&[0u8, 0xFF, 0x7E, 0x7D, 0x11, 0x13, 0x16]);
        }
        _ => {
            if !m.data.is_empty() {
                let i = g.int(0usize..m.data.len());
                m.data[i] ^= 1 << g.int(0u8..=7);
            }
        }
    }
    m
}

/// Generator for the differential CRC slice, shrinker/mutator attached.
pub fn diff_gen() -> impl ephyra::Gen<Value = DiffCase> {
    gen_diff.with_shrink(shrink_diff).with_mutate(mutate_diff).boxed()
}

/// One FD-table operation in a Bank-1 island sequence (A2-1094, `#10`).
/// `a`/`b` meaning by kind: Fdstat(fd, _) | Dup2(oldfd, newfd) |
/// Dup2Set(fd, obj). `bank2` selects the B1_CALL entry bank.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum OpKind {
    Fdstat,
    Dup2,
    Dup2Set,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Op {
    pub kind: OpKind,
    pub a: u8,
    pub b: u8,
    #[serde(default)]
    pub bank2: bool,
}

/// FD/procmli sequence case: Aux-Bank-0 FD columns live at
/// $B400 + (fd>=4)*$100 + (fd&3)*$40 for pid 0 (FD_COL_INDEX interleave);
/// column values are restricted to closed(0), small OFT indices (<8,
/// covered by the generated OFT_TYPE table), or device bytes (≥$80).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ProcCase {
    pub initial_cols: [u8; 8],
    pub oft_types: [u8; 8],
    pub ops: Vec<Op>,
}

pub const COL_VALUES: &[u8] = &[0, 0, 1, 2, 3, 5, 7, 0x80, 0x81, 0xFF];
pub const PROC_MAX_OPS: usize = 24;

impl ProcCase {
    pub fn in_support(&self) -> bool {
        self.ops.len() <= PROC_MAX_OPS
            && self.initial_cols.iter().all(|v| COL_VALUES.contains(v))
            && self.ops.iter().all(|op| match op.kind {
                OpKind::Dup2Set => op.a < 8 && COL_VALUES.contains(&op.b),
                _ => true,
            })
    }
    /// Shrink measure: op count dominates, then field distance from the
    /// minimal op (fd 1 / old 1,new 2 / fd 0,obj 0, bank1 entry).
    pub fn size(&self) -> u64 {
        let field = |op: &Op| -> u64 {
            let (ta, tb) = match op.kind {
                OpKind::Fdstat => (1u8, 0u8),
                OpKind::Dup2 => (1, 2),
                OpKind::Dup2Set => (0, 0),
            };
            (op.a as i64 - ta as i64).unsigned_abs()
                + (op.b as i64 - tb as i64).unsigned_abs()
                + if op.bank2 { 1 } else { 0 }
        };
        self.ops.len() as u64 * 1000 + self.ops.iter().map(field).sum::<u64>()
    }
    /// Column offset within the aux0 $B400 dump for `fd` (pid 0).
    pub fn col_offset(fd: u8) -> usize {
        (fd >= 4) as usize * 0x100 + (fd & 3) as usize * 0x40
    }
    /// Rust reference model: apply one op, returning (result, err);
    /// Dup2Set sets no result cells, reported as None.
    pub fn apply(&mut self, op: &Op) -> Option<(u8, u8)> {
        let col = |cols: &[u8; 8], fd: u8| -> u8 {
            if fd < 8 { cols[fd as usize] } else { 0 }
        };
        match op.kind {
            OpKind::Fdstat => {
                if op.a >= 8 || col(&self.initial_cols, op.a) == 0 {
                    Some((0xE1, 1))
                } else {
                    let c = col(&self.initial_cols, op.a);
                    Some((if c >= 0x80 { c } else { self.oft_types[c as usize] }, 0))
                }
            }
            OpKind::Dup2 => {
                if op.b >= 8 || op.a >= 8 || col(&self.initial_cols, op.a) == 0 {
                    Some((0xE1, 1))
                } else if op.a == op.b {
                    Some((op.b, 0))
                } else {
                    let c = col(&self.initial_cols, op.a);
                    self.initial_cols[op.b as usize] = c;
                    Some((op.b, 0))
                }
            }
            OpKind::Dup2Set => {
                self.initial_cols[op.a as usize] = op.b;
                None
            }
        }
    }
}

fn gen_fd(g: &mut Source) -> u8 {
    if g.bool_with(0.6) {
        *g.pick(&[0u8, 1, 2, 3, 4, 5, 6, 7, 8, 9, 255])
    } else {
        g.int(0u8..=255)
    }
}

fn gen_op(g: &mut Source) -> Op {
    // Dup2Set is excluded from generation: PRC_SET_FDOBJ selects the
    // column page from $D7 sign, which b1_dup2_set sets to the obj byte
    // -- its placement for fd>=4 / device objs does not match a clean
    // model (probed A2-1094). The fd0 device-byte case remains covered
    // by the bank1_slice fixture. Fdstat/Dup2 model exactly at the
    // slice's 30-case test budget; the A2-1100 discovery finding at
    // 150 cases is documented at the generator below.
    let kind = match g.int(0u8..=1) {
        0 => OpKind::Fdstat,
        _ => OpKind::Dup2,
    };
    let (a, b) = match kind {
        // A2-1100 campaign finding, root-caused in A2-1102 as a
        // harness bug (verdict A): the driver planted FD columns
        // referencing OFT slots without planting OFT_REFCNT, so
        // dup2-overwriting an fd referencing slot s dropped s's
        // refcount to 0 and PRC_DEC_OBJ freed OFT_TYPE[s]; a later
        // fdstat on another fd referencing s then returned 0
        // (dup2(2->1), dup2(3->1), fdstat(2) with col2=7). The
        // driver now plants consistent refcounts (proc.rs); the
        // concrete case is a regression test in proc_slice.rs and
        // generation stays unrestricted.
        OpKind::Fdstat => (gen_fd(g), 0),
        OpKind::Dup2 => (gen_fd(g), gen_fd(g)),
        OpKind::Dup2Set => (g.int(0u8..=7), *g.pick(COL_VALUES)),
    };
    Op { kind, a, b, bank2: g.bool_with(0.35) }
}

fn gen_proc(g: &mut Source) -> ProcCase {
    let initial_cols: [u8; 8] = std::array::from_fn(|_| *g.pick(COL_VALUES));
    let oft_types: [u8; 8] = std::array::from_fn(|_| g.int(0u8..=255));
    let n = if g.bool_with(0.3) {
        *g.pick(&[0usize, 1, 2, 3, 5, 8, 12, 24])
    } else {
        g.int(0usize..=PROC_MAX_OPS)
    };
    let ops = (0..n).map(|_| gen_op(g)).collect();
    ProcCase { initial_cols, oft_types, ops }
}

/// One-step shrinker only (see `shrink_case`): single-op removals and
/// single-field simplifications; Ephyra re-invokes per accepted step.
fn shrink_proc(c: &ProcCase, visitor: &mut dyn FnMut(ProcCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: ProcCase, visitor: &mut dyn FnMut(ProcCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.ops.len() {
        let mut ops = c.ops.clone();
        ops.remove(i);
        try_visit(ProcCase { ops, ..c.clone() }, visitor)?;
    }
    for (i, op) in c.ops.iter().enumerate() {
        let (ta, tb) = match op.kind {
            OpKind::Fdstat => (1u8, 0u8),
            OpKind::Dup2 => (1, 2),
            OpKind::Dup2Set => (0, 0),
        };
        let simp = |a: u8, b: u8, bank2: bool| {
            let mut ops = c.ops.clone();
            ops[i] = Op { a, b, bank2, ..ops[i] };
            ProcCase { ops, ..c.clone() }
        };
        if op.a != ta {
            try_visit(simp(ta, op.b, op.bank2), visitor)?;
        }
        if op.b != tb {
            try_visit(simp(op.a, tb, op.bank2), visitor)?;
        }
        if op.bank2 {
            // Note: clearing bank2 can remove the failure under mutation
            // (not accepted then); as a candidate it is still valid.
            try_visit(simp(op.a, op.b, false), visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_proc(c: &ProcCase, g: &mut Source) -> ProcCase {
    let mut m = c.clone();
    match g.int(0u8..=4) {
        0 => {
            m.initial_cols[g.int(0usize..8)] = *g.pick(COL_VALUES);
        }
        1 => {
            m.oft_types[g.int(0usize..8)] = g.int(0u8..=255);
        }
        2 if !m.ops.is_empty() => {
            let i = g.int(0usize..m.ops.len());
            m.ops[i] = gen_op(g);
        }
        3 => {
            if m.ops.len() < PROC_MAX_OPS {
                let at = g.int(0usize..=m.ops.len());
                m.ops.insert(at, gen_op(g));
            }
        }
        _ => {
            if m.ops.len() > 1 {
                let i = g.int(0usize..m.ops.len());
                m.ops.remove(i);
            }
        }
    }
    m
}

/// Generator for the FD/proc slice, shrinker/mutator attached.
pub fn proc_gen() -> impl ephyra::Gen<Value = ProcCase> {
    gen_proc.with_shrink(shrink_proc).with_mutate(mutate_proc).boxed()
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

/// One Minix VFS op (A2-1095, ROCK-P2c `#9`). Paths are absolute;
/// `data` is used by Write, `size` by Truncate, `path2` by Rename.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum VfsKind {
    Create,
    Mkdir,
    Write,
    Truncate,
    Unlink,
    Rmdir,
    Rename,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct VfsOp {
    pub kind: VfsKind,
    pub path: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub path2: String,
    #[serde(default)]
    pub offset: u32,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub data: Vec<u8>,
    #[serde(default)]
    pub size: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum VfsNode {
    Dir,
    File(Vec<u8>),
}

/// Rust reference model of the production `minix_rw.c` semantics.
/// Paths are full ("a" is "/a"); the root "/" always exists as a dir.
#[derive(Clone, Debug, Default)]
pub struct VfsModel {
    pub tree: std::collections::BTreeMap<String, VfsNode>,
}

pub const MX_ENOENT: i32 = -2;
pub const MX_EEXIST: i32 = -17;
pub const MX_ENOTDIR: i32 = -20;
pub const MX_EISDIR: i32 = -21;
pub const MX_EINVAL: i32 = -22;
pub const MX_ENOTEMPTY: i32 = -39;

impl VfsModel {
    /// A2-1145: `/tmp` and `/var/run` are pre-existing Bank-58 mount
    /// points, so ops inside them resolve even though the volatile tree
    /// only holds what was created.
    fn is_mount(path: &str) -> bool {
        path == "/tmp" || path == "/var/run"
    }
    pub(crate) fn node(&self, path: &str) -> Option<&VfsNode> {
        if path == "/" {
            return Some(&VfsNode::Dir);
        }
        self.tree.get(path)
    }
    fn exists(&self, path: &str) -> bool {
        path == "/" || Self::is_mount(path) || self.tree.contains_key(path)
    }
    fn is_dir(&self, path: &str) -> bool {
        path == "/" || Self::is_mount(path) || matches!(self.node(path), Some(VfsNode::Dir))
    }
    /// Split into (parent, name); None if name invalid (>30 or empty).
    fn split(path: &str) -> Result<(String, String), i32> {
        if path == "/" {
            return Err(MX_EINVAL);
        }
        match path.rfind('/') {
            Some(0) => {
                let name = &path[1..];
                if name.is_empty() || name.len() > 30 || name.contains('/') {
                    return Err(MX_EINVAL);
                }
                Ok(("/".to_string(), name.to_string()))
            }
            Some(i) => {
                let name = &path[i + 1..];
                if name.is_empty() || name.len() > 30 {
                    return Err(MX_EINVAL);
                }
                Ok((path[..i].to_string(), name.to_string()))
            }
            None => Err(MX_EINVAL),
        }
    }
    /// Lookup a parent path for create-like ops: walk components of
    /// `parent`; missing -> ENOENT, file intermediate -> ENOTDIR.
    fn lookup_dir(&self, parent: &str) -> Result<(), i32> {
        if parent == "/" || Self::is_mount(parent) {
            return Ok(());
        }
        let mut cur = String::new();
        for comp in parent.split('/').filter(|c| !c.is_empty()) {
            cur.push('/');
            cur.push_str(comp);
            match self.node(&cur) {
                None => return Err(MX_ENOENT),
                Some(VfsNode::File(_)) => return Err(MX_ENOTDIR),
                Some(VfsNode::Dir) => {}
            }
        }
        Ok(())
    }
    fn lookup_full(&self, path: &str) -> Result<(), i32> {
        if path == "/" {
            return Ok(());
        }
        // Walk all but last as dirs, then existence of last.
        let parent = path.rsplit_once('/').map(|(p, _)| if p.is_empty() { "/" } else { p }).unwrap_or("/");
        self.lookup_dir(parent)?;
        if self.node(path).is_none() {
            return Err(MX_ENOENT);
        }
        Ok(())
    }

    /// Apply one op; returns the production-style rc (0 / bytes for
    /// Write / negative MX_E*). Mutates the model on success.
    pub fn apply(&mut self, op: &VfsOp) -> i32 {
        match op.kind {
            VfsKind::Create | VfsKind::Mkdir => {
                let (parent, _) = match Self::split(&op.path) {
                    Ok(x) => x,
                    Err(e) => return e,
                };
                if let Err(e) = self.lookup_dir(&parent) {
                    return e;
                }
                if self.exists(&op.path) {
                    return MX_EEXIST;
                }
                self.tree.insert(
                    op.path.clone(),
                    if op.kind == VfsKind::Create { VfsNode::File(vec![]) } else { VfsNode::Dir },
                );
                0
            }
            VfsKind::Write => {
                if let Err(e) = self.lookup_full(&op.path) {
                    return e;
                }
                match self.tree.get_mut(&op.path) {
                    Some(VfsNode::Dir) => MX_EISDIR,
                    Some(VfsNode::File(data)) => {
                        let end = op.offset as usize + op.data.len();
                        if data.len() < end {
                            data.resize(end, 0);
                        }
                        data[op.offset as usize..end].copy_from_slice(&op.data);
                        op.data.len() as i32
                    }
                    None => MX_ENOENT,
                }
            }
            VfsKind::Truncate => {
                if let Err(e) = self.lookup_full(&op.path) {
                    return e;
                }
                match self.tree.get_mut(&op.path) {
                    Some(VfsNode::Dir) => MX_EISDIR,
                    Some(VfsNode::File(data)) => {
                        data.resize(op.size as usize, 0);
                        0
                    }
                    None => MX_ENOENT,
                }
            }
            VfsKind::Unlink => {
                let (parent, _) = match Self::split(&op.path) {
                    Ok(x) => x,
                    Err(e) => return e,
                };
                if let Err(e) = self.lookup_dir(&parent) {
                    return e;
                }
                match self.node(&op.path) {
                    None if self.is_dir(&op.path) => MX_EISDIR,
                    None => MX_ENOENT,
                    Some(VfsNode::Dir) => MX_EISDIR,
                    Some(VfsNode::File(_)) => {
                        self.tree.remove(&op.path);
                        0
                    }
                }
            }
            VfsKind::Rmdir => {
                if op.path == "/" {
                    return MX_EINVAL;
                }
                // Guest `mx_rmdir` runs `rw_split` (final-component
                // length validation) before lookup: an overlong final
                // name under a missing parent answers EINVAL, not
                // ENOENT (A2-1100 campaign probe, model fix).
                if let Err(e) = Self::split(&op.path) {
                    return e;
                }
                if let Err(e) = self.lookup_full(&op.path) {
                    return e;
                }
                if !self.is_dir(&op.path) {
                    return MX_ENOTDIR;
                }
                let prefix = format!("{}/", op.path);
                if self.tree.keys().any(|k| k.starts_with(&prefix)) {
                    return MX_ENOTEMPTY;
                }
                self.tree.remove(&op.path);
                0
            }
            VfsKind::Rename => {
                let (oparent, _) = match Self::split(&op.path) {
                    Ok(x) => x,
                    Err(e) => return e,
                };
                let (nparent, _) = match Self::split(&op.path2) {
                    Ok(x) => x,
                    Err(e) => return e,
                };
                if let Err(e) = self.lookup_dir(&oparent) {
                    return e;
                }
                if let Err(e) = self.lookup_dir(&nparent) {
                    return e;
                }
                if oparent != nparent {
                    return MX_EINVAL;
                }
                if !self.is_dir(&oparent) {
                    return MX_ENOTDIR;
                }
                if self.node(&op.path2).is_some() {
                    return MX_EEXIST;
                }
                if self.node(&op.path).is_none() {
                    return MX_ENOENT;
                }
                // Re-key the node and any subtree (dir rename).
                let old_prefix = format!("{}/", op.path);
                let moves: Vec<(String, String)> = self
                    .tree
                    .keys()
                    .filter(|k| k.as_str() == op.path.as_str() || k.starts_with(&old_prefix))
                    .map(|k| (k.clone(), format!("{}{}", op.path2, &k[op.path.len()..])))
                    .collect();
                let taken: Vec<(String, VfsNode)> = moves
                    .iter()
                    .map(|(o, _)| (o.clone(), self.tree.remove(o).unwrap()))
                    .collect();
                for (o, n) in moves {
                    let v = taken.iter().find(|(k, _)| *k == o).unwrap().1.clone();
                    let _ = &v;
                    self.tree.insert(n, v);
                }
                0
            }
        }
    }
}

/// Crash-durability mode (A2-1137 `#9`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum VfsSync {
    /// `mx_sync` + block flush after every op (durable prefix = cut).
    #[default]
    PerOp,
    /// Buffered dirty blocks: only `barrier` (and the clean end) flush;
    /// an abrupt exit loses everything written after the barrier.
    Buffered,
}

/// VFS property case: op sequence + optional crash-cut point.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct VfsCase {
    pub ops: Vec<VfsOp>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub cut: Option<usize>,
    #[serde(default)]
    pub sync: VfsSync,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub barrier: Option<usize>,
    /// A2-1137 `#9`: Bank-58 `/tmp`+`/var/run` isolation case (pure
    /// model: no image writes, volatile across reboot, no root-cache
    /// invalidation).
    #[serde(default)]
    pub tmpfs: bool,
    /// A2-1145 `#9`: mixed Minix `/` + Bank-58 `/tmp`/`/var/run` case
    /// (ops are routed by path prefix; mutually exclusive with `tmpfs`).
    #[serde(default)]
    pub mixed: bool,
}

pub const VFS_MAX_OPS: usize = 14;

impl VfsCase {
    /// Bank-58 namespace routing rule (A2-1145): these prefixes are the
    /// tmpfs side; everything else is Minix `/`.
    pub fn is_tmpfs_path(path: &str) -> bool {
        path.starts_with("/tmp/") || path.starts_with("/var/run/")
    }

    pub fn in_support(&self) -> bool {
        if self.ops.len() > VFS_MAX_OPS
            || self.cut.map_or(false, |c| c > self.ops.len())
            || self.barrier.map_or(false, |b| b > self.ops.len())
            || (self.tmpfs && self.mixed)
            || !self.ops.iter().all(|op| op.path.len() <= 40 && op.path2.len() <= 40)
        {
            return false;
        }
        if self.tmpfs {
            return self.ops.iter().all(|op| Self::is_tmpfs_path(&op.path));
        }
        if self.mixed {
            // Both namespaces present, and a rename target stays in the
            // source's namespace (the runner routes per op path).
            let has_tmpfs = self.ops.iter().any(|op| Self::is_tmpfs_path(&op.path));
            let has_minix = self.ops.iter().any(|op| !Self::is_tmpfs_path(&op.path));
            return has_tmpfs
                && has_minix
                && self.ops.iter().all(|op| {
                    op.path2.is_empty()
                        || Self::is_tmpfs_path(&op.path2) == Self::is_tmpfs_path(&op.path)
                });
        }
        true
    }
    /// Minix-side reference model (ops not in the Bank-58 namespace).
    pub fn minix_model(&self) -> VfsModel {
        self.minix_model_prefix(self.ops.len())
    }
    pub fn minix_model_prefix(&self, n: usize) -> VfsModel {
        let mut m = VfsModel::default();
        for op in &self.ops[..n.min(self.ops.len())] {
            if !Self::is_tmpfs_path(&op.path) {
                m.apply(op);
            }
        }
        m
    }
    /// Bank-58-side reference model (volatile namespace only).
    pub fn tmpfs_model(&self) -> VfsModel {
        let mut m = VfsModel::default();
        for op in &self.ops {
            if Self::is_tmpfs_path(&op.path) {
                m.apply(op);
            }
        }
        m
    }
    pub fn size(&self) -> u64 {
        let f = |op: &VfsOp| -> u64 {
            op.data.len() as u64 * 4
                + (op.offset / 64) as u64
                + (op.size / 64) as u64
                + if op.path == "/a" { 0 } else { 8 }
        };
        self.ops.len() as u64 * 10000 + self.ops.iter().map(f).sum::<u64>()
            + if self.cut.is_some() { 500 } else { 0 }
    }
    pub fn model(&self) -> VfsModel {
        let mut m = VfsModel::default();
        for op in &self.ops {
            m.apply(op);
        }
        m
    }
    pub fn model_prefix(&self, n: usize) -> VfsModel {
        let mut m = VfsModel::default();
        for op in &self.ops[..n.min(self.ops.len())] {
            m.apply(op);
        }
        m
    }
    pub fn expected_rcs(&self) -> Vec<i32> {
        let mut m = VfsModel::default();
        self.ops.iter().map(|op| m.apply(op)).collect()
    }
}

const VFS_NAMES: &[&str] = &["a", "b", "c", "dd", "longname01"];
const VFS_DIRS: &[&str] = &["", "d1", "d2"];

fn gen_vfs_path(g: &mut Source) -> String {
    let dir = g.pick(VFS_DIRS);
    let name = if g.bool_with(0.04) {
        "x".repeat(31) // over-long name: EINVAL path
    } else {
        g.pick(VFS_NAMES).to_string()
    };
    if dir.is_empty() {
        format!("/{name}")
    } else {
        format!("/{dir}/{name}")
    }
}

fn gen_vfs_op(g: &mut Source) -> VfsOp {
    let kind = match g.int(0u8..=6) {
        0 => VfsKind::Create,
        1 => VfsKind::Mkdir,
        2 => VfsKind::Write,
        3 => VfsKind::Truncate,
        4 => VfsKind::Unlink,
        5 => VfsKind::Rmdir,
        _ => VfsKind::Rename,
    };
    let path = gen_vfs_path(g);
    let mut op = VfsOp { kind, path, path2: String::new(), offset: 0, data: vec![], size: 0 };
    match kind {
        VfsKind::Write => {
            op.offset = if g.bool_with(0.5) { 0 } else { g.int(0u32..=4096) };
            let len = if g.bool_with(0.4) {
                *g.pick(&[0usize, 1, 5, 100, 1024, 2048])
            } else {
                g.int(0usize..=512)
            };
            op.data = (0..len).map(|_| g.int(0u8..=255)).collect();
        }
        VfsKind::Truncate => {
            op.size = if g.bool_with(0.4) {
                *g.pick(&[0u32, 1, 100, 1024, 4096])
            } else {
                g.int(0u32..=4096)
            };
        }
        VfsKind::Rename => {
            // Same-parent rename target (cross-dir EINVAL is in the model
            // via parent compare; generate it occasionally).
            let parent = match op.path.rfind('/') {
                Some(0) | None => "".to_string(),
                Some(i) => op.path[..i].to_string(),
            };
            let other_dir = if g.bool_with(0.7) { parent.clone() } else { format!("/{}", g.pick(VFS_DIRS)) };
            let name = g.pick(VFS_NAMES);
            op.path2 = if other_dir.is_empty() || other_dir == "/" {
                format!("/{name}")
            } else {
                format!("{other_dir}/{name}")
            };
        }
        _ => {}
    }
    op
}

fn gen_vfs(g: &mut Source) -> VfsCase {
    let n = if g.bool_with(0.3) {
        *g.pick(&[0usize, 1, 2, 3, 5, 8, 14])
    } else {
        g.int(0usize..=VFS_MAX_OPS)
    };
    let mut ops = (0..n).map(|_| gen_vfs_op(g)).collect::<Vec<_>>();
    let tmpfs = g.bool_with(0.2);
    // Mixed needs at least one op per namespace.
    let mixed = !tmpfs && n >= 2 && g.bool_with(0.18);
    if tmpfs {
        for op in &mut ops {
            route_vfs_tmpfs(g, op);
        }
    } else if mixed {
        // A2-1145: route a random subset to Bank-58; both namespaces
        // must survive so the mixed routing stays exercised.
        for op in &mut ops {
            if g.bool_with(0.4) {
                route_vfs_tmpfs(g, op);
            }
        }
        let has_tmpfs = ops.iter().any(|op| VfsCase::is_tmpfs_path(&op.path));
        let has_minix = ops.iter().any(|op| !VfsCase::is_tmpfs_path(&op.path));
        if !ops.is_empty() && !has_tmpfs {
            route_vfs_tmpfs(g, &mut ops[0]);
        }
        if !ops.is_empty() && !has_minix {
            unroute_vfs_tmpfs(&mut ops[0]);
        }
    }
    let cut = if g.bool_with(0.5) && n > 0 {
        Some(g.int(0usize..=n))
    } else {
        None
    };
    // Buffered durability only pairs with an explicit crash cut
    // (the no-crash path keeps the per-op-sync model).
    let sync = if !tmpfs && cut.is_some() && g.bool_with(0.25) {
        VfsSync::Buffered
    } else {
        VfsSync::PerOp
    };
    let barrier = if sync == VfsSync::Buffered {
        Some(g.int(0usize..=cut.unwrap_or(0)))
    } else {
        None
    };
    VfsCase { ops, cut, sync, barrier, tmpfs, mixed }
}

/// Route one op (and its rename target) into the Bank-58 namespace.
fn route_vfs_tmpfs(g: &mut Source, op: &mut VfsOp) {
    let name = op.path.trim_start_matches('/').replace('/', "_");
    op.path = format!(
        "{}/{}",
        if g.bool() { "/tmp" } else { "/var/run" },
        name
    );
    if !op.path2.is_empty() {
        let name2 = op.path2.trim_start_matches('/').replace('/', "_");
        op.path2 = format!(
            "{}/{}",
            if g.bool() { "/tmp" } else { "/var/run" },
            name2
        );
    }
}

/// Move one op (and its rename target) back to the Minix namespace.
fn unroute_vfs_tmpfs(op: &mut VfsOp) {
    let strip = |p: &str| -> String {
        let rest = p
            .strip_prefix("/tmp/")
            .or_else(|| p.strip_prefix("/var/run/"))
            .unwrap_or(p);
        format!("/{rest}")
    };
    op.path = strip(&op.path);
    if !op.path2.is_empty() {
        op.path2 = strip(&op.path2);
    }
}

/// One-step shrinker only (see `shrink_case`): single-op removals and
/// single-field simplifications toward the minimal op.
fn shrink_vfs(c: &VfsCase, visitor: &mut dyn FnMut(VfsCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: VfsCase, visitor: &mut dyn FnMut(VfsCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    // Removing an op before the cut shifts the cut; that is fine (the
    // cut index is clamped by in_support/model_prefix).
    for i in 0..c.ops.len() {
        let mut ops = c.ops.clone();
        ops.remove(i);
        let cut = c.cut.map(|x| x.min(ops.len()));
        let barrier = c.barrier.map(|x| x.min(ops.len()));
        try_visit(
            VfsCase { ops, cut, sync: c.sync, barrier, tmpfs: c.tmpfs, mixed: c.mixed },
            visitor,
        )?;
    }
    for i in 0..c.ops.len() {
        let simp = |ops: Vec<VfsOp>| {
            let _ = &ops[i];
            VfsCase { ops, ..c.clone() }
        };
        let mut v = c.ops.clone();
        if v[i].path != "/a" {
            v[i].path = "/a".into();
            try_visit(simp(v.clone()), visitor)?;
        }
        let mut v = c.ops.clone();
        if v[i].offset != 0 {
            v[i].offset = 0;
            try_visit(simp(v.clone()), visitor)?;
        }
        let mut v = c.ops.clone();
        if !v[i].data.is_empty() {
            v[i].data.clear();
            try_visit(simp(v.clone()), visitor)?;
        }
        let mut v = c.ops.clone();
        if v[i].size != 0 {
            v[i].size = 0;
            try_visit(simp(v.clone()), visitor)?;
        }
        let mut v = c.ops.clone();
        if !v[i].path2.is_empty() && v[i].path2 != "/b" {
            v[i].path2 = "/b".into();
            try_visit(simp(v), visitor)?;
        }
    }
    if c.cut.is_some() {
        try_visit(VfsCase { cut: None, ..c.clone() }, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_vfs(c: &VfsCase, g: &mut Source) -> VfsCase {
    let mut m = c.clone();
    match g.int(0u8..=3) {
        0 if !m.ops.is_empty() => {
            let i = g.int(0usize..m.ops.len());
            m.ops[i] = gen_vfs_op(g);
        }
        1 => {
            if m.ops.len() < VFS_MAX_OPS {
                let at = g.int(0usize..=m.ops.len());
                m.ops.insert(at, gen_vfs_op(g));
            }
        }
        2 => {
            if m.ops.len() > 1 {
                let i = g.int(0usize..m.ops.len());
                m.ops.remove(i);
            }
        }
        _ => {
            m.cut = if g.bool() && !m.ops.is_empty() {
                Some(g.int(0usize..=m.ops.len()))
            } else {
                None
            };
        }
    }
    if let Some(c) = m.cut {
        m.cut = Some(c.min(m.ops.len()));
    }
    // Keep tmpfs mutants in the Bank-58 namespace so every mutant is in
    // support (the generators' paths are all routed through /tmp//var/run).
    if m.tmpfs {
        for op in &mut m.ops {
            if !VfsCase::is_tmpfs_path(&op.path) {
                op.path = format!("/tmp/{}", op.path.trim_start_matches('/').replace('/', "_"));
            }
            if !op.path2.is_empty() && !VfsCase::is_tmpfs_path(&op.path2) {
                op.path2 = format!("/tmp/{}", op.path2.trim_start_matches('/').replace('/', "_"));
            }
        }
    } else if m.mixed && m.ops.len() < 2 {
        // Too few ops left to hold both namespaces: drop to Minix-only.
        m.mixed = false;
        for op in &mut m.ops {
            if VfsCase::is_tmpfs_path(&op.path) {
                unroute_vfs_tmpfs(op);
            }
        }
    } else if m.mixed {
        // A2-1145: keep the mutant namespace-valid and mixed (>=1 op on
        // each side) so it stays in support.
        for op in &mut m.ops {
            if !op.path2.is_empty()
                && VfsCase::is_tmpfs_path(&op.path2) != VfsCase::is_tmpfs_path(&op.path)
            {
                if VfsCase::is_tmpfs_path(&op.path) {
                    op.path2 = format!(
                        "/tmp/{}",
                        op.path2.trim_start_matches('/').replace('/', "_")
                    );
                } else {
                    unroute_vfs_tmpfs(op);
                }
            }
        }
        let has_tmpfs = m.ops.iter().any(|op| VfsCase::is_tmpfs_path(&op.path));
        let has_minix = m.ops.iter().any(|op| !VfsCase::is_tmpfs_path(&op.path));
        if !m.ops.is_empty() && !has_tmpfs {
            let name = m.ops[0].path.trim_start_matches('/').replace('/', "_");
            m.ops[0].path = format!("/tmp/{name}");
            if !m.ops[0].path2.is_empty() {
                let name2 = m.ops[0].path2.trim_start_matches('/').replace('/', "_");
                m.ops[0].path2 = format!("/tmp/{name2}");
            }
        }
        if !m.ops.is_empty() && !has_minix {
            unroute_vfs_tmpfs(&mut m.ops[0]);
        }
    }
    m
}

/// Generator for the VFS slice, shrinker/mutator attached.
pub fn vfs_gen() -> impl ephyra::Gen<Value = VfsCase> {
    gen_vfs.with_shrink(shrink_vfs).with_mutate(mutate_vfs).boxed()
}

/// One wire segment in a SLIP sequence case (A2-1096, ROCK-P2d `#8`).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case", tag = "kind")]
pub enum Seg {
    /// Correctly encoded frame.
    Frame { ty: u8, body: Vec<u8> },
    /// Encoded frame with one wire byte XORed at `flip_at`.
    Corrupt { ty: u8, body: Vec<u8>, flip_at: usize, xor: u8 },
    /// First `keep` wire bytes of an encoded frame (truncated).
    Truncated { ty: u8, body: Vec<u8>, keep: usize },
    /// Raw wire bytes (garbage, stray FLAG/ESC, partial frames).
    Raw(Vec<u8>),
    /// FLAG + 600 plain bytes + FLAG (receiver overflow path).
    Oversize,
}

impl Seg {
    pub fn size(&self) -> u64 {
        match self {
            Seg::Frame { body, .. } | Seg::Truncated { body, .. } => 100 + body.len() as u64,
            Seg::Corrupt { body, .. } => 120 + body.len() as u64,
            Seg::Raw(b) => b.len() as u64,
            Seg::Oversize => 50,
        }
    }
    pub fn frame_parts(&self) -> Option<(u8, &[u8])> {
        match self {
            Seg::Frame { ty, body } | Seg::Corrupt { ty, body, .. } | Seg::Truncated { ty, body, .. } => {
                Some((*ty, body))
            }
            _ => None,
        }
    }
}

/// Net/SLIP sequence case.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct NetCase {
    pub segs: Vec<Seg>,
}

pub const NET_MAX_SEGS: usize = 6;

impl NetCase {
    pub fn in_support(&self) -> bool {
        self.segs.len() <= NET_MAX_SEGS
            && self.segs.iter().all(|s| match s {
                Seg::Frame { body, .. } | Seg::Corrupt { body, .. } | Seg::Truncated { body, .. } => {
                    body.len() <= 600
                }
                Seg::Raw(b) => b.len() <= 64,
                Seg::Oversize => true,
            })
    }
    pub fn size(&self) -> u64 {
        self.segs.len() as u64 * 1000 + self.segs.iter().map(|s| s.size()).sum::<u64>()
    }
}

const NET_BYTES: &[u8] = &[0x00, 0x11, 0x13, 0x16, 0x41, 0x7D, 0x7E, 0xFF, 0x42];

fn gen_net_body(g: &mut Source) -> Vec<u8> {
    let len = if g.bool_with(0.35) {
        *g.pick(&[0usize, 1, 2, 3, 16, 100, 572, 573, 574, 600])
    } else {
        g.int(0usize..=64)
    };
    (0..len)
        .map(|_| {
            if g.bool_with(0.5) {
                g.int(0u8..=255)
            } else {
                *g.pick(NET_BYTES)
            }
        })
        .collect()
}

fn gen_seg(g: &mut Source) -> Seg {
    match g.int(0u8..=4) {
        0 => Seg::Frame { ty: g.int(0u8..=255), body: gen_net_body(g) },
        1 => Seg::Corrupt {
            ty: g.int(0u8..=255),
            body: gen_net_body(g),
            flip_at: g.int(0usize..=8),
            xor: if g.bool_with(0.5) { 0xFF } else { g.int(1u8..=255) },
        },
        2 => Seg::Truncated {
            ty: g.int(0u8..=255),
            body: gen_net_body(g),
            keep: g.int(0usize..=20),
        },
        3 => {
            let n = g.int(0usize..=20);
            Seg::Raw(
                (0..n)
                    .map(|_| {
                        if g.bool_with(0.6) {
                            *g.pick(NET_BYTES)
                        } else {
                            g.int(0u8..=255)
                        }
                    })
                    .collect(),
            )
        }
        _ => Seg::Oversize,
    }
}

fn gen_net(g: &mut Source) -> NetCase {
    let n = if g.bool_with(0.3) {
        *g.pick(&[0usize, 1, 2, 3, 6])
    } else {
        g.int(0usize..=NET_MAX_SEGS)
    };
    NetCase { segs: (0..n).map(|_| gen_seg(g)).collect() }
}

/// One-step shrinker only (see `shrink_case`): seg removals and
/// single-field simplifications (body prefixes incl. a lone $16 byte,
/// flip/keep to 0, raw truncation).
fn shrink_net(c: &NetCase, visitor: &mut dyn FnMut(NetCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: NetCase, visitor: &mut dyn FnMut(NetCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.segs.len() {
        let mut segs = c.segs.clone();
        segs.remove(i);
        try_visit(NetCase { segs }, visitor)?;
    }
    for i in 0..c.segs.len() {
        let with = |segs: Vec<Seg>| NetCase { segs };
        let simp_body = |body: &Vec<u8>| -> Vec<Vec<u8>> {
            let mut out = vec![vec![], vec![0x16]];
            if !body.is_empty() {
                out.push(body[..1].to_vec());
                out.push(body[..body.len() / 2].to_vec());
                out.push(body[..body.len() - 1].to_vec());
            }
            out.retain(|b| b.len() < body.len());
            out.sort();
            out.dedup();
            out
        };
        match &c.segs[i] {
            Seg::Frame { ty, body } => {
                for b in simp_body(body) {
                    let mut segs = c.segs.clone();
                    segs[i] = Seg::Frame { ty: *ty, body: b };
                    try_visit(with(segs), visitor)?;
                }
            }
            Seg::Corrupt { ty, body, flip_at, xor } => {
                for b in simp_body(body) {
                    let mut segs = c.segs.clone();
                    segs[i] = Seg::Corrupt { ty: *ty, body: b, flip_at: *flip_at, xor: *xor };
                    try_visit(with(segs), visitor)?;
                }
                if *flip_at != 0 {
                    let mut segs = c.segs.clone();
                    segs[i] = Seg::Corrupt { ty: *ty, body: body.clone(), flip_at: 0, xor: *xor };
                    try_visit(with(segs), visitor)?;
                }
            }
            Seg::Truncated { ty, body, keep } => {
                for b in simp_body(body) {
                    let mut segs = c.segs.clone();
                    segs[i] = Seg::Truncated { ty: *ty, body: b, keep: *keep };
                    try_visit(with(segs), visitor)?;
                }
                if *keep != 0 {
                    let mut segs = c.segs.clone();
                    segs[i] = Seg::Truncated { ty: *ty, body: body.clone(), keep: 0 };
                    try_visit(with(segs), visitor)?;
                }
            }
            Seg::Raw(b) => {
                if !b.is_empty() {
                    let mut segs = c.segs.clone();
                    segs[i] = Seg::Raw(b[..b.len() - 1].to_vec());
                    try_visit(with(segs), visitor)?;
                }
            }
            Seg::Oversize => {}
        }
    }
    ControlFlow::Continue(())
}

fn mutate_net(c: &NetCase, g: &mut Source) -> NetCase {
    let mut m = c.clone();
    match g.int(0u8..=3) {
        0 if !m.segs.is_empty() => {
            let i = g.int(0usize..m.segs.len());
            m.segs[i] = gen_seg(g);
        }
        1 => {
            if m.segs.len() < NET_MAX_SEGS {
                let at = g.int(0usize..=m.segs.len());
                m.segs.insert(at, gen_seg(g));
            }
        }
        2 => {
            if m.segs.len() > 1 {
                let i = g.int(0usize..m.segs.len());
                m.segs.remove(i);
            }
        }
        _ => {
            if !m.segs.is_empty() {
                let i = g.int(0usize..m.segs.len());
                m.segs[i] = gen_seg(g);
            }
        }
    }
    m
}

/// Generator for the net/SLIP slice, shrinker/mutator attached.
pub fn net_gen() -> impl ephyra::Gen<Value = NetCase> {
    gen_net.with_shrink(shrink_net).with_mutate(mutate_net).boxed()
}

/// Adversarial guest-cycle case (A2-1098, ROCK-P2e `#7`): a COPYIN
/// bulk-transfer case with IRQ injection excluded (handler cycles are
/// not part of the transfer guardrail). Reuses the CopyCase axes —
/// length, src/dst offsets (page-crossing), card state, bank.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PerfCase {
    pub case: CopyCase,
}

impl PerfCase {
    pub fn in_support(&self) -> bool {
        self.case.direction == Direction::CopyIn
            && self.case.irq_at_cycle.is_none()
            && self.case.in_support()
    }
    pub fn size(&self) -> u64 {
        self.case.size()
    }
    pub fn to_copy_case(&self) -> CopyCase {
        let mut c = self.case.clone();
        c.irq_at_cycle = None;
        c
    }
}

fn gen_perf(g: &mut Source) -> PerfCase {
    let mut case = gen_direction(g, Direction::CopyIn);
    case.irq_at_cycle = None;
    PerfCase { case }
}

/// One-step shrinker only (see `shrink_case`): delegate to the CopyCase
/// shrinker, IRQ always cleared on candidates.
fn shrink_perf(c: &PerfCase, visitor: &mut dyn FnMut(PerfCase) -> ControlFlow<()>) -> ControlFlow<()> {
    shrink_case(&c.case, &mut |mut cand| {
        cand.irq_at_cycle = None;
        visitor(PerfCase { case: cand })
    })
}

fn mutate_perf(c: &PerfCase, g: &mut Source) -> PerfCase {
    let mut case = mutate_case(&c.case, g);
    case.irq_at_cycle = None;
    PerfCase { case }
}

/// Generator for the adversarial cycle slice, shrinker/mutator attached.
pub fn perf_gen() -> impl ephyra::Gen<Value = PerfCase> {
    gen_perf.with_shrink(shrink_perf).with_mutate(mutate_perf).boxed()
}

/// tinyfmt integer-formatting case (A2-1100, `#6` expansion): a signed
/// decimal value for `tf_i32` and a 16-bit value for `tf_hex16` /
/// `tf_hex8u` in `sdk/maux/include/tinyfmt.h`. Guest input is the
/// 6-byte little-endian pair (i32, u16) on stdin.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TinyCase {
    pub v: i32,
    pub h: u16,
}

impl TinyCase {
    pub fn in_support(&self) -> bool {
        true
    }
    /// Shrink measure: magnitude of `v` plus `h`; minimal case is 0/0.
    pub fn size(&self) -> u64 {
        (self.v as i64).unsigned_abs() + self.h as u64
    }
}

fn gen_tiny(g: &mut Source) -> TinyCase {
    let v = if g.bool_with(0.45) {
        *g.pick(&[
            0i32, 1, -1, 8, 9, 10, 18, 19, 99, 100, -9, -10, -99, 255, 256, 4095, 65535,
            -65536, 1_000_000, i32::MAX, i32::MIN,
        ])
    } else {
        g.int(-1_000_000i32..=1_000_000)
    };
    let h = if g.bool_with(0.35) {
        *g.pick(&[0u16, 1, 0xFF, 0x100, 0xAB, 0xCD, 0x7FFF, 0x8000, 0xFFFF])
    } else {
        g.int(0u16..=0xFFFF)
    };
    TinyCase { v, h }
}

/// One-step shrinker only (see `shrink_case`): candidates toward 0 and
/// toward the single-digit mutation boundary (9/10 with sign).
fn shrink_tiny(c: &TinyCase, visitor: &mut dyn FnMut(TinyCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: TinyCase, visitor: &mut dyn FnMut(TinyCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    let sign = if c.v < 0 { -1 } else { 1 };
    for cand_v in [0i32, c.v / 2, sign * 9, sign * 10, c.v - sign] {
        if cand_v != c.v {
            try_visit(TinyCase { v: cand_v, ..c.clone() }, visitor)?;
        }
    }
    if c.h != 0 {
        try_visit(TinyCase { h: 0, ..c.clone() }, visitor)?;
    }
    if c.h / 2 != c.h {
        try_visit(TinyCase { h: c.h / 2, ..c.clone() }, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_tiny(c: &TinyCase, g: &mut Source) -> TinyCase {
    let mut m = c.clone();
    match g.int(0u8..=2) {
        0 => m.v = g.int(-1_000_000i32..=1_000_000),
        1 => m.h = g.int(0u16..=0xFFFF),
        _ => {
            m.v = c.v.wrapping_add(g.int(-100i32..=100));
            m.h = c.h.wrapping_add(g.int(0u16..=255));
        }
    }
    m
}

/// Generator for the tinyfmt differential slice, shrinker/mutator attached.
pub fn tiny_gen() -> impl ephyra::Gen<Value = TinyCase> {
    gen_tiny.with_shrink(shrink_tiny).with_mutate(mutate_tiny).boxed()
}

/// `KSEG_CALL` / `KSTAT_MASK` case (A2-1109, port of the A2-1103
/// `check-direct-kstat-mask.py` fixture): the 48 annex PCB state bytes
/// planted in aux bank 0, plus an optional IRQ offset in the last 3000
/// cycles of the fixture (the op-2 window).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct KstatCase {
    pub states: Vec<u8>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub irq_offset: Option<u32>,
}

impl KstatCase {
    pub fn in_support(&self) -> bool {
        self.states.len() == 48 && self.irq_offset.map_or(true, |o| o <= 2999)
    }

    /// Strictly-decreasing measure: fewer live slots, no IRQ, early IRQ
    /// offset. Minimal case = all UNUSED, no IRQ.
    pub fn size(&self) -> u64 {
        self.states.iter().filter(|&&s| s != 0).count() as u64
            + if self.irq_offset.is_some() { 16 } else { 0 }
            + self.irq_offset.map_or(0, |o| o as u64 / 64)
    }
}

fn gen_kstat(g: &mut Source) -> KstatCase {
    let mode = g.int(0u8..=4);
    let states = (0..48)
        .map(|i| match mode {
            0 => 0,                                   // empty
            1 => *g.pick(&[0u8, 1, 2, 3, 4, 5]),      // sparse-ish
            2 => 1,                                   // full
            3 => {
                if i % 2 == 0 { 1 } else { 0 }        // alternating
            }
            _ => {
                if g.bool_with(0.3) {
                    0
                } else {
                    *g.pick(&[1u8, 2, 3, 4, 5, 0xFF])
                }
            }
        })
        .collect();
    let irq_offset = if g.bool_with(0.4) { Some(g.int(0u32..=2999)) } else { None };
    KstatCase { states, irq_offset }
}

/// One-step shrinker only: clear one stretch of states, or drop/clamp the
/// IRQ offset. Candidates stay under a small bound (A2-1089 OOM lesson).
fn shrink_kstat(c: &KstatCase, visitor: &mut dyn FnMut(KstatCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: KstatCase, visitor: &mut dyn FnMut(KstatCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    // Clear the first live half (or a single live byte when small).
    let live: Vec<usize> = c.states.iter().enumerate().filter(|(_, &s)| s != 0).map(|(i, _)| i).collect();
    if !live.is_empty() {
        let mut cand = c.states.clone();
        for &i in live.iter().take((live.len() + 1) / 2) {
            cand[i] = 0;
        }
        try_visit(KstatCase { states: cand, ..c.clone() }, visitor)?;
    }
    if c.irq_offset.is_some() {
        try_visit(KstatCase { irq_offset: None, ..c.clone() }, visitor)?;
    }
    if c.irq_offset.map_or(false, |o| o != 0) {
        try_visit(KstatCase { irq_offset: Some(0), ..c.clone() }, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_kstat(c: &KstatCase, g: &mut Source) -> KstatCase {
    let mut m = c.clone();
    match g.int(0u8..=3) {
        0 => {
            let i = g.int(0usize..48);
            m.states[i] = *g.pick(&[0u8, 1, 2, 3, 4, 5, 0xFF]);
        }
        1 => {
            let i = g.int(0usize..48);
            m.states[i] = 0;
        }
        2 => {
            m.irq_offset = if g.bool() { Some(g.int(0u32..=2999)) } else { None };
        }
        _ => {
            let n = g.int(1usize..=8);
            for _ in 0..n {
                let i = g.int(0usize..48);
                m.states[i] = *g.pick(&[0u8, 1, 3, 5]);
            }
        }
    }
    m
}

/// Generator for the KSTAT_MASK slice, shrinker/mutator attached.
pub fn kstat_gen() -> impl ephyra::Gen<Value = KstatCase> {
    gen_kstat.with_shrink(shrink_kstat).with_mutate(mutate_kstat).boxed()
}

/// P4.10c expanded LC bank-1 island case (A2-1109): the fixture's parm
/// axes for the new entries (PSTAT slot/mode-0 target, SIGNAL signo and
/// action) plus an optional IRQ offset in the island window. The rest of
/// the `check-direct-bank1.py` sequence is fixed.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct B1cCase {
    pub pstat_slot: u8,   // 0..=63; 48..=63 -> ERR_INVAL
    pub signo: u8,        // 1..=15 (SIGNAL/SIGPEND)
    pub action: u8,       // 0=DFL, 1=IGN, 2=CATCH
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub irq_offset: Option<u32>, // 0..=1300 (the traced island window)
}

impl B1cCase {
    pub fn in_support(&self) -> bool {
        self.pstat_slot <= 63
            && (1..=15).contains(&self.signo)
            && self.action <= 2
            && self.irq_offset.map_or(true, |o| o <= 1300)
    }

    /// Minimal case: slot 0, signo 1, action CATCH, no IRQ.
    pub fn size(&self) -> u64 {
        (self.pstat_slot as u64)
            + (self.signo as u64 - 1)
            + (self.action as u64).abs_diff(2)
            + if self.irq_offset.is_some() { 32 } else { 0 }
            + self.irq_offset.map_or(0, |o| o as u64 / 64)
    }
}

fn gen_b1c(g: &mut Source) -> B1cCase {
    let pstat_slot = if g.bool_with(0.25) {
        *g.pick(&[0u8, 1, 7, 47, 48, 63])
    } else {
        g.int(0u8..=63)
    };
    let signo = if g.bool_with(0.25) {
        *g.pick(&[1u8, 2, 8, 9, 15])
    } else {
        g.int(1u8..=15)
    };
    let action = *g.pick(&[0u8, 1, 2]);
    let irq_offset = if g.bool_with(0.5) { Some(g.int(0u32..=1300)) } else { None };
    B1cCase { pstat_slot, signo, action, irq_offset }
}

fn shrink_b1c(c: &B1cCase, visitor: &mut dyn FnMut(B1cCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: B1cCase, visitor: &mut dyn FnMut(B1cCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.pstat_slot > 0 {
        try_visit(B1cCase { pstat_slot: if c.pstat_slot >= 48 { 48 } else { 0 }, ..c.clone() }, visitor)?;
    }
    if c.signo > 1 {
        try_visit(B1cCase { signo: 1, ..c.clone() }, visitor)?;
    }
    if c.action != 2 {
        try_visit(B1cCase { action: 2, ..c.clone() }, visitor)?;
    }
    if c.irq_offset.is_some() {
        try_visit(B1cCase { irq_offset: None, ..c.clone() }, visitor)?;
    }
    if c.irq_offset.map_or(false, |o| o != 0) {
        try_visit(B1cCase { irq_offset: Some(0), ..c.clone() }, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_b1c(c: &B1cCase, g: &mut Source) -> B1cCase {
    let mut m = c.clone();
    match g.int(0u8..=3) {
        0 => m.pstat_slot = g.int(0u8..=63),
        1 => m.signo = g.int(1u8..=15),
        2 => m.action = g.int(0u8..=2),
        _ => m.irq_offset = if g.bool() { Some(g.int(0u32..=1300)) } else { None },
    }
    m
}

/// Generator for the P4.10c island slice, shrinker/mutator attached.
pub fn b1c_gen() -> impl ephyra::Gen<Value = B1cCase> {
    gen_b1c.with_shrink(shrink_b1c).with_mutate(mutate_b1c).boxed()
}

/// SSC flow-control case (A2-1127, patch 0026): ring occupancy when the
/// first window opens, the peer burst (bytes at the 9600-baud character
/// time), the peer's in-flight allowance after RTS goes high, and the
/// read/write window schedule the netd loop exercises.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SscCase {
    pub initial_bytes: u16,
    pub burst: u16,
    pub inflight: u8,
    pub write_windows: u8,
    pub write_cycles: u32,
    pub read_windows: u8,
    pub read_cycles: u32,
    pub resume_cycles: u32,
}

impl SscCase {
    pub fn in_support(&self) -> bool {
        let windows = self.write_windows as u32 + self.read_windows as u32;
        self.initial_bytes <= 250
            && (1..=200).contains(&self.burst)
            && self.inflight <= 4
            && (1..=8).contains(&windows)
            && self.write_windows <= 6
            && self.read_windows <= 6
            && (1_000..=300_000).contains(&self.write_cycles)
            && (1_000..=300_000).contains(&self.read_cycles)
            && self.resume_cycles <= 5_000
            // The clean model holds at 192 + inflight per release cycle,
            // so this bound keeps it drop-free by construction.
            && self.initial_bytes as u32
                + windows * (self.inflight as u32 + 1)
                + 1
                <= crate::ssc::RING_CAP as u32
    }

    /// Strictly-decreasing measure: fewer banks/bytes first, then windows.
    pub fn size(&self) -> u64 {
        self.initial_bytes as u64
            + self.burst as u64 * 2
            + (self.write_windows as u64 + self.read_windows as u64) * 64
            + (self.write_cycles as u64 + self.read_cycles as u64) / 1_000
            + self.inflight as u64 * 8
            + self.resume_cycles as u64 / 100
    }
}

fn gen_ssc(g: &mut Source) -> SscCase {
    let initial_bytes = if g.bool_with(0.5) {
        *g.pick(&[0u16, 64, 128, 180, 190, 200, 240])
    } else {
        g.int(0u16..=250)
    };
    let burst = if g.bool_with(0.5) {
        *g.pick(&[1u16, 2, 63, 64, 128, 160, 200])
    } else {
        g.int(1u16..=200)
    };
    let write_windows = *g.pick(&[0u8, 1, 2, 3, 6]);
    let read_windows = if write_windows == 0 {
        *g.pick(&[1u8, 2, 3])
    } else {
        g.int(0u8..=(8 - write_windows))
    };
    let write_cycles = *g.pick(&[1_000u32, 10_000, 37_000, 100_000, 300_000]);
    let read_cycles = *g.pick(&[1_000u32, 10_000, 37_000, 100_000, 300_000]);
    let inflight = *g.pick(&[0u8, 1, 2, 3, 4]);
    let resume_cycles = *g.pick(&[0u32, 1_063, 2_126, 5_000]);
    SscCase {
        initial_bytes,
        burst,
        inflight,
        write_windows,
        write_cycles,
        read_windows,
        read_cycles,
        resume_cycles,
    }
}

/// One-step shrinker only (see `shrink_case`).
fn shrink_ssc(c: &SscCase, visitor: &mut dyn FnMut(SscCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: SscCase, visitor: &mut dyn FnMut(SscCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.initial_bytes > 0 {
        try_visit(SscCase { initial_bytes: c.initial_bytes / 2, ..c.clone() }, visitor)?;
    }
    if c.burst > 1 {
        try_visit(SscCase { burst: (c.burst / 2).max(1), ..c.clone() }, visitor)?;
    }
    if c.write_windows > 1 {
        try_visit(SscCase { write_windows: 1, ..c.clone() }, visitor)?;
    }
    if c.read_windows > 1 {
        try_visit(SscCase { read_windows: 1, ..c.clone() }, visitor)?;
    }
    if c.read_windows > 0 {
        try_visit(SscCase { read_windows: 0, ..c.clone() }, visitor)?;
    }
    if c.write_cycles > 1_000 {
        try_visit(SscCase { write_cycles: 1_000, ..c.clone() }, visitor)?;
    }
    if c.read_cycles > 1_000 {
        try_visit(SscCase { read_cycles: 1_000, ..c.clone() }, visitor)?;
    }
    if c.inflight > 0 {
        try_visit(SscCase { inflight: 0, ..c.clone() }, visitor)?;
    }
    if c.resume_cycles > 0 {
        try_visit(SscCase { resume_cycles: 0, ..c.clone() }, visitor)?;
    }
    ControlFlow::Continue(())
}

/// Clamp a mutated case back into support (Ephyra's `check_mutator`
/// treats an out-of-support mutant as a failure).
fn repair_ssc(mut m: SscCase) -> SscCase {
    m.burst = m.burst.clamp(1, 200);
    m.inflight = m.inflight.min(4);
    m.write_windows = m.write_windows.min(6);
    m.read_windows = m.read_windows.min(6);
    while m.write_windows as u32 + m.read_windows as u32 > 8 {
        if m.read_windows > 0 {
            m.read_windows -= 1;
        } else {
            m.write_windows -= 1;
        }
    }
    let windows = m.write_windows as u32 + m.read_windows as u32;
    while m.initial_bytes as u32 + windows * (m.inflight as u32 + 1) + 1
        > crate::ssc::RING_CAP as u32
    {
        if m.initial_bytes > 0 {
            m.initial_bytes -= 1;
        } else if m.inflight > 0 {
            m.inflight -= 1;
        } else if m.read_windows > 0 {
            m.read_windows -= 1;
        } else {
            m.write_windows = m.write_windows.max(1);
            break;
        }
    }
    m.write_cycles = m.write_cycles.clamp(1_000, 300_000);
    m.read_cycles = m.read_cycles.clamp(1_000, 300_000);
    m.resume_cycles = m.resume_cycles.min(5_000);
    m
}

fn mutate_ssc(c: &SscCase, g: &mut Source) -> SscCase {
    let mut m = c.clone();
    match g.int(0u8..=4) {
        0 => m.initial_bytes = g.int(0u16..=250),
        1 => m.burst = g.int(1u16..=200),
        2 => {
            m.write_windows = g.int(0u8..=6);
            m.read_windows = if m.write_windows == 0 { 1 } else { g.int(0u8..=6) };
        }
        3 => {
            m.write_cycles = *g.pick(&[1_000u32, 10_000, 100_000, 300_000]);
            m.read_cycles = *g.pick(&[1_000u32, 10_000, 100_000, 300_000]);
        }
        _ => {
            m.inflight = g.int(0u8..=4);
            m.resume_cycles = *g.pick(&[0u32, 1_063, 5_000]);
        }
    }
    repair_ssc(m)
}

/// Generator for the SSC flow-control slice, shrinker/mutator attached.
pub fn ssc_gen() -> impl ephyra::Gen<Value = SscCase> {
    gen_ssc.with_shrink(shrink_ssc).with_mutate(mutate_ssc).boxed()
}

/// RamWorks bank-layout case (A2-1121, P5.2): the probed bank count and
/// whether the build carries the tmpfs module at all. Edge counts follow
/// `check-a21122-banks.py` (4/7/8) plus the assignment's 16/64 and
/// non-power-of-two probes.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct RamworksCase {
    pub banks: u16,
    pub tmpfs_build: bool,
}

impl RamworksCase {
    pub fn in_support(&self) -> bool {
        (crate::ramworks::A2K_MIN_BANKS..=128).contains(&self.banks)
    }

    /// Strictly-decreasing measure: fewer banks first, then no tmpfs.
    pub fn size(&self) -> u64 {
        self.banks as u64 * 2 + if self.tmpfs_build { 1 } else { 0 }
    }
}

fn gen_ramworks(g: &mut Source) -> RamworksCase {
    let banks = if g.bool_with(0.6) {
        *g.pick(&[4u16, 5, 7, 8, 9, 16, 32, 48, 63, 64, 127, 128, 13, 37])
    } else {
        g.int(4u16..=128)
    };
    let tmpfs_build = g.bool_with(0.8);
    RamworksCase { banks, tmpfs_build }
}

/// One-step shrinker only (see `shrink_case`).
fn shrink_ramworks(c: &RamworksCase, visitor: &mut dyn FnMut(RamworksCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: RamworksCase, visitor: &mut dyn FnMut(RamworksCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.banks > crate::ramworks::A2K_MIN_BANKS {
        try_visit(RamworksCase { banks: crate::ramworks::A2K_MIN_BANKS, ..c.clone() }, visitor)?;
        let mid = (c.banks / 2).max(crate::ramworks::A2K_MIN_BANKS);
        if mid != c.banks {
            try_visit(RamworksCase { banks: mid, ..c.clone() }, visitor)?;
        }
    }
    if c.tmpfs_build {
        try_visit(RamworksCase { tmpfs_build: false, ..c.clone() }, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_ramworks(c: &RamworksCase, g: &mut Source) -> RamworksCase {
    let mut m = c.clone();
    match g.int(0u8..=1) {
        0 => {
            let d = g.int(1u16..=16);
            m.banks = (c.banks + d).min(128).max(crate::ramworks::A2K_MIN_BANKS);
        }
        _ => m.tmpfs_build = !c.tmpfs_build,
    }
    m
}

/// Generator for the RamWorks layout slice, shrinker/mutator attached.
pub fn ramworks_gen() -> impl ephyra::Gen<Value = RamworksCase> {
    gen_ramworks.with_shrink(shrink_ramworks).with_mutate(mutate_ramworks).boxed()
}

/// One `/boot/cmdline` word in a runlevel case.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Cmd {
    Single,
    Runlevel(u8),
    /// A malformed `runlevel=` word (`runlevel=x`): the parser errors and
    /// the caller falls back to DEFAULT_RUNLEVEL.
    Bad,
    Other,
}

/// P5.1 runlevel case (A2-1127): DEFAULT_RUNLEVEL, per-service explicit
/// overrides (-1 unset / 0 no / 1 yes for dmesg, timesync, inetd, crond,
/// netd, httpd, gopherd) and the boot cmdline words.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct RunlevelCase {
    pub default_runlevel: u8,
    pub enable: [i8; 7],
    pub cmdline: Vec<Cmd>,
}

impl RunlevelCase {
    pub fn in_support(&self) -> bool {
        (1..=3).contains(&self.default_runlevel)
            && self.enable.iter().all(|e| (-1..=1).contains(e))
            && self.cmdline.len() <= 8
    }

    /// Strictly-decreasing measure: level 2 first, then no overrides and
    /// no cmdline words (the minimal default workstation).
    pub fn size(&self) -> u64 {
        (self.default_runlevel as i64 - 2).unsigned_abs()
            + self.enable.iter().filter(|e| **e != -1).count() as u64 * 4
            + self.cmdline.len() as u64 * 8
    }
}

fn gen_runlevel(g: &mut Source) -> RunlevelCase {
    let default_runlevel = *g.pick(&[1u8, 2, 3]);
    let mut enable = [-1i8; 7];
    for e in enable.iter_mut() {
        *e = match g.int(0u8..=4) {
            0 => -1,
            1 => 0,
            2 => 1,
            _ => -1,
        };
    }
    let n = g.int(0usize..=3);
    let cmdline = (0..n)
        .map(|_| match g.int(0u8..=4) {
            0 => Cmd::Single,
            1 => Cmd::Runlevel(1),
            2 => Cmd::Runlevel(3),
            3 => Cmd::Bad,
            _ => Cmd::Other,
        })
        .collect();
    RunlevelCase { default_runlevel, enable, cmdline }
}

/// One-step shrinker only (see `shrink_case`).
fn shrink_runlevel(c: &RunlevelCase, visitor: &mut dyn FnMut(RunlevelCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: RunlevelCase, visitor: &mut dyn FnMut(RunlevelCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.default_runlevel != 2 {
        try_visit(RunlevelCase { default_runlevel: 2, ..c.clone() }, visitor)?;
    }
    if c.enable.iter().any(|e| *e != -1) {
        try_visit(RunlevelCase { enable: [-1; 7], ..c.clone() }, visitor)?;
    }
    if !c.cmdline.is_empty() {
        try_visit(RunlevelCase { cmdline: Vec::new(), ..c.clone() }, visitor)?;
        let half = c.cmdline.len() / 2;
        if half < c.cmdline.len() {
            try_visit(RunlevelCase { cmdline: c.cmdline[..half].to_vec(), ..c.clone() }, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_runlevel(c: &RunlevelCase, g: &mut Source) -> RunlevelCase {
    let mut m = c.clone();
    match g.int(0u8..=3) {
        0 => m.default_runlevel = *g.pick(&[1u8, 2, 3]),
        1 => {
            let i = g.int(0usize..7);
            m.enable[i] = *g.pick(&[-1i8, 0, 1]);
        }
        2 => {
            m.enable = [-1; 7];
            m.default_runlevel = 2;
        }
        _ => {
            if m.cmdline.len() < 8 {
                m.cmdline.push(match g.int(0u8..=4) {
                    0 => Cmd::Single,
                    1 => Cmd::Runlevel(2),
                    2 => Cmd::Runlevel(3),
                    3 => Cmd::Bad,
                    _ => Cmd::Other,
                });
            }
        }
    }
    m
}

/// Generator for the runlevel slice, shrinker/mutator attached.
pub fn runlevel_gen() -> impl ephyra::Gen<Value = RunlevelCase> {
    gen_runlevel.with_shrink(shrink_runlevel).with_mutate(mutate_runlevel).boxed()
}

// ------------------------------------------------------------------
// A2-1128: kstat_mask slice (P4.11a) + doas slice (P4.6)
// ------------------------------------------------------------------

/// One scheduling operation on the 48-slot annex PCB table.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "op", rename_all = "snake_case")]
pub enum PcbOp {
    /// Spawn into an explicit slot; a no-op unless the slot is UNUSED.
    Spawn { slot: u8, state: u8 },
    /// Spawn into the lowest UNUSED slot (the kernel allocator's order).
    SpawnNext { state: u8 },
    /// Live slot -> zombie.
    Zombie { slot: u8 },
    /// Zombie -> UNUSED (the wait() reap).
    Reap { slot: u8 },
}

/// A spawn/exit/zombie/reap/slot-reuse schedule; the oracle applies it to
/// an empty table and compares the batched mask with a 48-slot scan.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct KstatMaskCase {
    pub ops: Vec<PcbOp>,
}

const KSTAT_MASK_MAX_OPS: usize = 64;

fn pcb_live_state(g: &mut Source) -> u8 {
    *g.pick(&[1u8, 2, 3, 5]) // RUNNABLE/RUNNING/BLOCKED/STOPPED
}

fn pcb_slot(g: &mut Source) -> u8 {
    if g.int(0u8..2) == 0 {
        *g.pick(&[0u8, 7, 8, 39, 40, 47])
    } else {
        g.int(0u8..48)
    }
}

impl KstatMaskCase {
    pub fn in_support(&self) -> bool {
        self.ops.len() <= KSTAT_MASK_MAX_OPS
            && self.ops.iter().all(|op| match op {
                PcbOp::Spawn { slot, state } => *slot < 48 && (1..=5).contains(state),
                PcbOp::SpawnNext { state } => (1..=5).contains(state),
                PcbOp::Zombie { slot } | PcbOp::Reap { slot } => *slot < 48,
            })
    }

    /// Strictly-decreasing measure: prefer few ops, low slots, RUNNABLE.
    pub fn size(&self) -> u64 {
        self.ops
            .iter()
            .map(|op| match op {
                PcbOp::Spawn { slot, state } => 1 + *slot as u64 + (*state as u64).saturating_sub(1),
                PcbOp::SpawnNext { state } => 8 + (*state as u64).saturating_sub(1),
                PcbOp::Zombie { slot } | PcbOp::Reap { slot } => 1 + *slot as u64,
            })
            .sum()
    }
}

fn gen_kstat_mask(g: &mut Source) -> KstatMaskCase {
    let n = g.int(1usize..=20);
    let mut ops = Vec::new();
    for _ in 0..n {
        ops.push(match g.int(0u8..=7) {
            0 | 1 | 2 => PcbOp::Spawn { slot: pcb_slot(g), state: pcb_live_state(g) },
            3 => PcbOp::SpawnNext { state: pcb_live_state(g) },
            4 | 5 => PcbOp::Zombie { slot: pcb_slot(g) },
            _ => PcbOp::Reap { slot: pcb_slot(g) },
        });
    }
    KstatMaskCase { ops }
}

fn shrink_kstat_mask(
    c: &KstatMaskCase,
    visitor: &mut dyn FnMut(KstatMaskCase) -> ControlFlow<()>,
) -> ControlFlow<()> {
    let try_visit = |cand: KstatMaskCase, visitor: &mut dyn FnMut(KstatMaskCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    let n = c.ops.len();
    if n > 1 {
        for i in 0..n.min(3) {
            let mut ops = c.ops.clone();
            ops.remove(i);
            try_visit(KstatMaskCase { ops }, visitor)?;
        }
        if n > 2 {
            try_visit(KstatMaskCase { ops: c.ops[..n / 2].to_vec() }, visitor)?;
        }
    }
    for i in 0..n.min(2) {
        let variant = |op: PcbOp| -> KstatMaskCase {
            let mut ops = c.ops.clone();
            ops[i] = op;
            KstatMaskCase { ops }
        };
        match c.ops[i] {
            PcbOp::Spawn { slot, state } => {
                if slot > 0 {
                    try_visit(variant(PcbOp::Spawn { slot: 0, state }), visitor)?;
                }
                if state > 1 {
                    try_visit(variant(PcbOp::Spawn { slot, state: 1 }), visitor)?;
                }
            }
            PcbOp::SpawnNext { state } => {
                try_visit(variant(PcbOp::Spawn { slot: 0, state }), visitor)?;
            }
            PcbOp::Zombie { slot } if slot > 0 => {
                try_visit(variant(PcbOp::Zombie { slot: 0 }), visitor)?;
            }
            PcbOp::Reap { slot } if slot > 0 => {
                try_visit(variant(PcbOp::Reap { slot: 0 }), visitor)?;
            }
            _ => {}
        }
    }
    ControlFlow::Continue(())
}

fn mutate_kstat_mask(c: &KstatMaskCase, g: &mut Source) -> KstatMaskCase {
    let mut m = c.clone();
    if m.ops.is_empty() {
        m.ops.push(PcbOp::Spawn { slot: pcb_slot(g), state: pcb_live_state(g) });
        return m;
    }
    match g.int(0u8..=3) {
        0 => {
            let i = g.int(0..m.ops.len());
            m.ops.remove(i);
        }
        1 => {
            let i = g.int(0..m.ops.len());
            m.ops[i] = PcbOp::Spawn { slot: pcb_slot(g), state: pcb_live_state(g) };
        }
        2 => {
            let i = g.int(0..m.ops.len());
            m.ops[i] = PcbOp::Zombie { slot: pcb_slot(g) };
        }
        _ => {
            if m.ops.len() < 24 {
                m.ops.push(PcbOp::SpawnNext { state: pcb_live_state(g) });
            }
        }
    }
    if m.ops.len() > 24 {
        m.ops.truncate(24);
    }
    m
}

/// Generator for the kstat_mask slice, shrinker/mutator attached.
pub fn kstat_mask_gen() -> impl ephyra::Gen<Value = KstatMaskCase> {
    gen_kstat_mask.with_shrink(shrink_kstat_mask).with_mutate(mutate_kstat_mask).boxed()
}

// ---- doas ----------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DoasRuleCase {
    pub action: u8, // 0 deny, 1 permit
    pub nopass: bool,
    pub is_group: bool,
    pub subject: String,
    pub target: String, // "" = any target
    pub cmd: String,    // "" = any command
}

/// One rendered conf line.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum DoasLine {
    Rule(DoasRuleCase),
    /// One of `crate::doas::BAD_LINES`.
    Bad(u8),
    /// A blank line (comment/blank must be skipped by the parser).
    Skip,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DoasCase {
    pub lines: Vec<DoasLine>,
    pub user: String,
    pub groups: Vec<String>,
    pub target: String,
    pub cmd: String,
}

const DOAS_USERS: [&str; 4] = ["alice", "bob", "carol", "dave"];
const DOAS_GROUPS: [&str; 3] = ["wheel", "staff", "users"];
const DOAS_PATHS: [&str; 4] = ["/bin/ls", "/usr/bin/cat", "/bin/echo", "/opt/tool"];

impl DoasCase {
    pub fn in_support(&self) -> bool {
        let rules = self.lines.iter().filter(|l| matches!(l, DoasLine::Rule(_))).count();
        let bad = self.lines.iter().filter(|l| matches!(l, DoasLine::Bad(_))).count();
        rules <= 8
            && bad <= 6
            && self.lines.len() <= 20
            && !self.user.is_empty()
            && self.user.len() < 24
            && self.groups.len() <= 4
            && self.groups.iter().all(|g| !g.is_empty() && g.len() < 24)
            && !self.target.is_empty()
            && self.target.len() < 24
            && !self.cmd.is_empty()
            && self.cmd.len() < 72
            && self.lines.iter().all(|l| match l {
                DoasLine::Rule(r) => {
                    !r.subject.is_empty()
                        && r.subject.len() < 24
                        && r.target.len() < 24
                        && r.cmd.len() < 72
                        && r.action <= 1
                        && (!r.nopass || r.action == 1)
                }
                DoasLine::Bad(id) => (*id as usize) < crate::doas::BAD_LINES.len(),
                DoasLine::Skip => true,
            })
    }

    /// Strictly-decreasing measure: rendered conf + request size.
    pub fn size(&self) -> u64 {
        let conf: usize = self
            .lines
            .iter()
            .map(|l| match l {
                DoasLine::Rule(r) => {
                    8 + r.subject.len()
                        + r.target.len()
                        + r.cmd.len()
                        + (r.is_group as usize)
                        + (r.nopass as usize) * 7
                }
                DoasLine::Bad(_) => 12,
                DoasLine::Skip => 1,
            })
            .sum();
        (conf
            + self.user.len()
            + self.target.len()
            + self.cmd.len()
            + self.groups.iter().map(|g| g.len() + 1).sum::<usize>()) as u64
    }
}

fn gen_doas(g: &mut Source) -> DoasCase {
    let user = DOAS_USERS[g.int(0usize..4)].to_string();
    let mut groups = Vec::new();
    for gr in DOAS_GROUPS {
        if g.int(0u8..2) == 0 {
            groups.push(gr.to_string());
        }
    }
    let target = DOAS_USERS[g.int(0usize..4)].to_string();
    let cmd = DOAS_PATHS[g.int(0usize..4)].to_string();
    let n = g.int(0usize..=8);
    let mut lines = Vec::new();
    for _ in 0..n {
        lines.push(match g.int(0u8..=9) {
            0 => DoasLine::Bad(g.int(0u8..10)),
            1 => DoasLine::Skip,
            _ => {
                let action = if g.int(0u8..4) == 0 { 0 } else { 1 };
                let nopass = action == 1 && g.int(0u8..2) == 0;
                let is_group = g.int(0u8..3) == 0;
                let subject = if is_group {
                    DOAS_GROUPS[g.int(0usize..3)].to_string()
                } else {
                    DOAS_USERS[g.int(0usize..4)].to_string()
                };
                let rtarget = if g.int(0u8..2) == 0 {
                    String::new()
                } else {
                    DOAS_USERS[g.int(0usize..4)].to_string()
                };
                let rcmd = if g.int(0u8..2) == 0 {
                    String::new()
                } else {
                    DOAS_PATHS[g.int(0usize..4)].to_string()
                };
                DoasLine::Rule(DoasRuleCase { action, nopass, is_group, subject, target: rtarget, cmd: rcmd })
            }
        });
    }
    // A precedence pair (two matching rules, opposite actions): first
    // match and last match must disagree.
    if g.int(0u8..2) == 0 {
        lines.push(DoasLine::Rule(DoasRuleCase {
            action: 1,
            nopass: false,
            is_group: false,
            subject: user.clone(),
            target: String::new(),
            cmd: String::new(),
        }));
        lines.push(DoasLine::Rule(DoasRuleCase {
            action: 0,
            nopass: false,
            is_group: false,
            subject: user.clone(),
            target: String::new(),
            cmd: String::new(),
        }));
    }
    DoasCase { lines, user, groups, target, cmd }
}

fn shrink_doas(
    c: &DoasCase,
    visitor: &mut dyn FnMut(DoasCase) -> ControlFlow<()>,
) -> ControlFlow<()> {
    let try_visit = |cand: DoasCase, visitor: &mut dyn FnMut(DoasCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    let n = c.lines.len();
    if n > 2 {
        for i in 0..n.min(3) {
            let mut lines = c.lines.clone();
            lines.remove(i);
            try_visit(DoasCase { lines, ..c.clone() }, visitor)?;
        }
        if n > 4 {
            try_visit(DoasCase { lines: c.lines[..n / 2].to_vec(), ..c.clone() }, visitor)?;
        }
    }
    for i in 0..n.min(2) {
        if let DoasLine::Rule(r) = &c.lines[i] {
            if !r.target.is_empty() {
                let mut lines = c.lines.clone();
                if let DoasLine::Rule(r2) = &mut lines[i] {
                    r2.target.clear();
                }
                try_visit(DoasCase { lines, ..c.clone() }, visitor)?;
            }
            if !r.cmd.is_empty() {
                let mut lines = c.lines.clone();
                if let DoasLine::Rule(r2) = &mut lines[i] {
                    r2.cmd.clear();
                }
                try_visit(DoasCase { lines, ..c.clone() }, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_doas(c: &DoasCase, g: &mut Source) -> DoasCase {
    let mut m = c.clone();
    match g.int(0u8..=3) {
        0 => {
            if m.lines.len() < 20 {
                m.lines.push(DoasLine::Bad(g.int(0u8..10)));
            }
        }
        1 => {
            if m.lines.len() < 20 {
                m.lines.push(DoasLine::Skip);
            }
        }
        2 => {
            if !m.lines.is_empty() {
                let i = g.int(0..m.lines.len());
                if let DoasLine::Rule(r) = &mut m.lines[i] {
                    if !r.target.is_empty() {
                        r.target.clear();
                    } else if !r.cmd.is_empty() {
                        r.cmd.clear();
                    } else {
                        r.action ^= 1;
                        if r.action == 0 {
                            r.nopass = false;
                        }
                    }
                }
            }
        }
        _ => {
            if !m.lines.is_empty() {
                let i = g.int(0..m.lines.len());
                if let DoasLine::Rule(r) = &mut m.lines[i] {
                    r.action ^= 1;
                    if r.action == 0 {
                        r.nopass = false;
                    }
                }
            }
        }
    }
    if m.lines.len() > 20 {
        m.lines.truncate(20);
    }
    m
}

/// Generator for the doas slice, shrinker/mutator attached.
pub fn doas_gen() -> impl ephyra::Gen<Value = DoasCase> {
    gen_doas.with_shrink(shrink_doas).with_mutate(mutate_doas).boxed()
}

// ------------------------------------------------------------------
// A2-1130: zx02 plan slice + pkg slice
// ------------------------------------------------------------------

/// One ZX02 token. `Lit` writes raw bytes, `Rep` copies from the current
/// offset, `New` copies after re-encoding the offset (>= 2 bytes).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "tok", rename_all = "snake_case")]
pub enum Zx02Tok {
    Lit { bytes: Vec<u8> },
    Rep { len: u16 },
    New { len: u16, offset: u16 },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Zx02End {
    /// A clean end-of-stream marker.
    Eos,
    /// Drop the last `k` stream bytes (truncation).
    Truncate(u16),
    /// Flip bit `bit` of stream byte `index`.
    Flip { index: u16, bit: u8 },
}

/// A token plan: it fixes both the intended payload and the exact stream
/// (the encoder in `crate::zx02::emit` serializes it).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Zx02Plan {
    pub toks: Vec<Zx02Tok>,
    pub end: Zx02End,
}

/// Encoded length of a plan's token stream (EOS end), i.e. the byte
/// length `apply_end` bounds `Truncate`/`Flip` against.
fn zx02_encoded_len(plan: &Zx02Plan) -> usize {
    crate::zx02::emit(&Zx02Plan { toks: plan.toks.clone(), end: Zx02End::Eos })
        .map(|s| s.len())
        .unwrap_or(0)
}

impl Zx02Plan {
    pub fn in_support(&self) -> bool {
        if self.toks.is_empty() || self.toks.len() > 16 {
            return false;
        }
        let shapes_ok = self.toks.iter().all(|t| match t {
            Zx02Tok::Lit { bytes } => !bytes.is_empty() && bytes.len() <= 256,
            Zx02Tok::Rep { len } => (1..=256).contains(len),
            Zx02Tok::New { len, offset } => (2..=256).contains(len) && (1..=4096).contains(offset),
        });
        if !shapes_ok {
            return false;
        }
        // The state machine is representable only when the stream starts
        // with a literal and never has two literal or two repeat tokens in
        // a row (the encoder cannot transition between those states).
        let mut prev: Option<u8> = None;
        for t in &self.toks {
            let kind = match t {
                Zx02Tok::Lit { .. } => 0u8,
                Zx02Tok::Rep { .. } => 1,
                Zx02Tok::New { .. } => 2,
            };
            match prev {
                None if kind != 0 => return false,
                Some(0) if kind == 0 => return false,
                Some(1) if kind == 1 => return false,
                Some(2) if kind == 1 => return false,
                _ => {}
            }
            prev = Some(kind);
        }
        // A2-1143: the corrupt ends are only in support when they land
        // inside the encoded stream, exactly as `apply_end` requires
        // (`Truncate(k)` drops the last k bytes, `Flip` patches a byte).
        // Without this the generator can hand `run_zx02` a plan it
        // rejects (`truncate beyond stream` / `flip out of range`).
        match self.end {
            Zx02End::Eos => true,
            Zx02End::Truncate(k) => {
                let len = zx02_encoded_len(self);
                k >= 1 && (k as usize) < len
            }
            Zx02End::Flip { index, bit } => {
                let len = zx02_encoded_len(self);
                (index as usize) < len && bit <= 7
            }
        }
    }

    /// Strictly-decreasing measure: fewer tokens, shorter literals, and
    /// an EOS end before the corrupt ends.
    pub fn size(&self) -> u64 {
        let toks: u64 = self
            .toks
            .iter()
            .map(|t| match t {
                Zx02Tok::Lit { bytes } => 4 + bytes.len() as u64,
                Zx02Tok::Rep { len } => 8 + *len as u64,
                Zx02Tok::New { len, offset } => 16 + *len as u64 + *offset as u64,
            })
            .sum();
        toks + match self.end {
            Zx02End::Eos => 0,
            Zx02End::Truncate(k) => 4 + k as u64,
            Zx02End::Flip { index, .. } => 8 + index as u64,
        }
    }
}

fn zx02_lit_bytes(g: &mut Source, len: usize) -> Vec<u8> {
    (0..len).map(|_| g.int(b'a'..=b'd')).collect()
}

fn zx02_lens(g: &mut Source) -> u16 {
    *g.pick(&[1u16, 2, 3, 8, 16, 64, 255, 256])
}

fn gen_zx02(g: &mut Source) -> Zx02Plan {
    let mut toks: Vec<Zx02Tok> = Vec::new();
    let mut dpos: usize;
    let lit_len = if g.int(0u8..4) == 0 { *g.pick(&[1usize, 256]) } else { g.int(1usize..=64) };
    let first = zx02_lit_bytes(g, lit_len);
    let mut off = 1usize;
    toks.push(Zx02Tok::Lit { bytes: first });
    dpos = lit_len;

    let extra = g.int(0usize..=3);
    for _ in 0..extra {
        let last_is_lit = matches!(toks.last(), Some(Zx02Tok::Lit { .. }));
        let last_is_rep = matches!(toks.last(), Some(Zx02Tok::Rep { .. }));
        let kind = g.int(0u8..=3);
        let last_is_new = matches!(toks.last(), Some(Zx02Tok::New { .. }));
        if kind == 0 || (kind == 3 && last_is_lit) {
            let len = zx02_lens(g);
            if last_is_rep {
                // Rep -> Rep is unrepresentable; a New at the current
                // offset (1) is equivalent for the first match.
                toks.push(Zx02Tok::New { len, offset: 1 });
                off = 1;
                dpos += len as usize;
            } else if last_is_new {
                // New -> Rep has no state transition; emit literals.
                let bytes = zx02_lit_bytes(g, len.min(32) as usize);
                dpos += bytes.len();
                toks.push(Zx02Tok::Lit { bytes });
            } else {
                toks.push(Zx02Tok::Rep { len });
                dpos += len as usize;
            }
        } else if kind == 1 || kind == 2 {
            let maxoff = dpos.min(4096).max(1);
            let offset = if g.int(0u8..4) == 0 {
                (*g.pick(&[1u16, 2, 3, 255, 256, 512, 4096])).min(maxoff as u16)
            } else {
                g.int(1..=maxoff as u16)
            };
            let len = zx02_lens(g);
            toks.push(Zx02Tok::New { len, offset });
            off = offset as usize;
            dpos += len as usize;
        } else {
            let len = g.int(1usize..=32);
            let bytes = zx02_lit_bytes(g, len);
            toks.push(Zx02Tok::Lit { bytes });
            dpos += len;
        }
    }
    let _ = off;

    // Choose the end after emitting, so truncate/flip always land in range.
    let draft = Zx02Plan { toks, end: Zx02End::Eos };
    let stream_len = zx02_encoded_len(&draft).max(1);
    let end = match g.int(0u8..=9) {
        0..=6 => Zx02End::Eos,
        // `apply_end` rejects `k >= stream_len`; only 1..=stream_len-1
        // is representable (A2-1143).
        7 if stream_len >= 2 => {
            Zx02End::Truncate(g.int(1..=(stream_len - 1).min(4) as u16))
        }
        8 => Zx02End::Flip {
            index: g.int(0..stream_len.min(48) as u16),
            bit: g.int(0u8..=7),
        },
        _ => Zx02End::Flip {
            index: g.int(0..stream_len.min(48) as u16),
            bit: g.int(0u8..=7),
        },
    };
    Zx02Plan { toks: draft.toks, end }
}

fn shrink_zx02(c: &Zx02Plan, visitor: &mut dyn FnMut(Zx02Plan) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: Zx02Plan, visitor: &mut dyn FnMut(Zx02Plan) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    let n = c.toks.len();
    if n > 1 {
        for i in 0..n.min(2) {
            let mut toks = c.toks.clone();
            toks.remove(i);
            try_visit(Zx02Plan { toks, end: c.end }, visitor)?;
        }
    }
    for i in 0..n.min(2) {
        match c.toks[i] {
            Zx02Tok::Lit { ref bytes } if bytes.len() > 1 => {
                let mut toks = c.toks.clone();
                toks[i] = Zx02Tok::Lit { bytes: bytes[..1].to_vec() };
                try_visit(Zx02Plan { toks, end: c.end }, visitor)?;
            }
            Zx02Tok::Rep { len } if len > 1 => {
                let mut toks = c.toks.clone();
                toks[i] = Zx02Tok::Rep { len: 1 };
                try_visit(Zx02Plan { toks, end: c.end }, visitor)?;
            }
            Zx02Tok::New { len, offset } => {
                if len > 2 {
                    let mut toks = c.toks.clone();
                    toks[i] = Zx02Tok::New { len: 2, offset };
                    try_visit(Zx02Plan { toks, end: c.end }, visitor)?;
                }
                if offset > 1 {
                    let mut toks = c.toks.clone();
                    toks[i] = Zx02Tok::New { len, offset: 1 };
                    try_visit(Zx02Plan { toks, end: c.end }, visitor)?;
                }
            }
            _ => {}
        }
    }
    if c.end != Zx02End::Eos {
        try_visit(Zx02Plan { toks: c.toks.clone(), end: Zx02End::Eos }, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_zx02(c: &Zx02Plan, g: &mut Source) -> Zx02Plan {
    let mut m = c.clone();
    match g.int(0u8..=3) {
        0 => {
            if !m.toks.is_empty() {
                let i = g.int(0..m.toks.len());
                m.toks[i] = Zx02Tok::Rep { len: zx02_lens(g) };
            }
        }
        1 => {
            if m.toks.len() < 16 {
                m.toks.push(Zx02Tok::New { len: zx02_lens(g), offset: 1 });
            }
        }
        2 => {
            m.end = match g.int(0u8..=3) {
                0 => Zx02End::Eos,
                1 => Zx02End::Truncate(1),
                2 => Zx02End::Truncate(2),
                _ => Zx02End::Flip { index: 0, bit: g.int(0u8..=7) },
            };
        }
        _ => {
            if let Some(Zx02Tok::Rep { len }) = m.toks.last().cloned() {
                m.toks.pop();
                m.toks.push(Zx02Tok::Lit { bytes: zx02_lit_bytes(g, len.min(32) as usize) });
            }
        }
    }
    if !m.in_support() {
        m = Zx02Plan { toks: c.toks.clone(), end: Zx02End::Eos };
    }
    m
}

/// Generator for the zx02 slice, shrinker/mutator attached.
pub fn zx02_gen() -> impl ephyra::Gen<Value = Zx02Plan> {
    gen_zx02.with_shrink(shrink_zx02).with_mutate(mutate_zx02).boxed()
}
// ---- pkg -----------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PkgOrigin {
    pub label: String,
    /// `(relpath, bytes)` files under the origin directory.
    pub files: Vec<(String, Vec<u8>)>,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PkgRepo {
    /// Sidecar `#pkg-repo` origin label (None: no origin sidecar).
    pub origin: Option<String>,
    /// Raw index lines (already newline-free).
    pub lines: Vec<String>,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PkgCase {
    pub origins: Vec<PkgOrigin>,
    pub repos: Vec<PkgRepo>,
    /// Raw `/var/db/pkg/installed.txt` lines.
    pub installed: Vec<String>,
    /// Pre-existing bindir files `(name, bytes)`.
    pub prior: Vec<(String, Vec<u8>)>,
}

impl PkgCase {
    pub fn in_support(&self) -> bool {
        self.origins.len() <= 3
            && self.repos.len() <= 4
            && self.installed.len() <= 8
            && self.prior.len() <= 4
            && self.origins.iter().all(|o| {
                !o.label.is_empty()
                    && o.label.len() <= 8
                    && o.files.len() <= 4
                    && o.files.iter().all(|(rel, data)| {
                        !rel.is_empty() && rel.len() <= 200 && !rel.contains('\n') && data.len() <= 64
                    })
            })
            && self.repos.iter().all(|r| {
                r.lines.len() <= 8
                    && r.lines.iter().all(|l| l.len() <= 300 && !l.contains('\n'))
                    && r.origin.as_ref().map(|o| !o.is_empty() && o.len() <= 8).unwrap_or(true)
            })
            && self.installed.iter().all(|l| l.len() <= 300 && !l.contains('\n'))
            && self.prior.iter().all(|(n, d)| {
                !n.is_empty() && n.len() <= 32 && !n.contains('/') && !n.contains('\n') && d.len() <= 64
            })
    }

    pub fn size(&self) -> u64 {
        let mut s: u64 = (self.origins.len() + self.repos.len() + self.installed.len() + self.prior.len()) as u64 * 64;
        for o in &self.origins {
            s += o.label.len() as u64;
            for (rel, d) in &o.files {
                s += 16 + rel.len() as u64 + d.len() as u64;
            }
        }
        for r in &self.repos {
            s += 8 * r.lines.len() as u64;
            for l in &r.lines {
                s += l.len() as u64;
            }
        }
        for l in &self.installed {
            s += l.len() as u64;
        }
        for (n, d) in &self.prior {
            s += n.len() as u64 + d.len() as u64;
        }
        s
    }
}

const PKG_NAMES: [&str; 6] = ["app", "tool", "alpha", "beta7", "nine", "app.one"];
const PKG_VERS: [&str; 4] = ["1.0", "0.1.0", "2", "9.9"];

fn pkg_bad_line(g: &mut Source) -> String {
    let sha = "0".repeat(64);
    match g.int(0u8..=8) {
        0 => "short|1.0|3".into(),
        1 => format!("tool|1.0|3|{sha}|files/x|sum|extra"),
        2 => format!("../evil|1.0|3|{sha}|files/x|sum"),
        3 => format!("tool|1.0|3|{sha}|../x|sum"),
        4 => format!("tool|1.0|3|{sha}|/abs/x|sum"),
        5 => format!("tool|1.0|x|{sha}|files/x|sum"),
        6 => "tool|1.0|3|shortsha|files/x|sum".into(),
        7 => format!("tool|1.0|3|{sha}|files/x|sum with | pipe"),
        _ => format!(
            "{}|1.0|3|{sha}|files/x|s",
            "averyveryverylongpackagenamethatislongerthansixtyfourcharacters"
        ),
    }
}

fn gen_pkg(g: &mut Source) -> PkgCase {
    let npkg = g.int(1usize..=2);
    let name_base = g.int(0usize..6);
    let mut pkgs: Vec<(String, String, String, Vec<u8>)> = Vec::new();
    for i in 0..npkg {
        let name = PKG_NAMES[(name_base + i) % 6].to_string();
        let version = PKG_VERS[g.int(0usize..4)].to_string();
        let relpath = format!("files/{}.bin", name.to_lowercase());
        let len = g.int(1usize..=24);
        let payload: Vec<u8> = (0..len).map(|_| g.int(b'a'..=b'z')).collect();
        pkgs.push((name, version, relpath, payload));
    }
    let mut origins = vec![PkgOrigin {
        label: "o0".into(),
        files: pkgs.iter().map(|(_, _, rp, p)| (rp.clone(), p.clone())).collect(),
    }];
    if g.int(0u8..3) == 0 {
        origins.push(PkgOrigin {
            label: "o1".into(),
            files: pkgs.iter().take(1).map(|(_, _, rp, p)| (rp.clone(), p.clone())).collect(),
        });
    }
    let nrepos = g.int(1usize..=3);
    let mut repos = Vec::new();
    for _ in 0..nrepos {
        let origin = match g.int(0u8..=9) {
            0 => None,
            1 | 2 => Some("o1".to_string()),
            _ => Some("o0".to_string()),
        };
        let nl = g.int(0usize..=3);
        let mut lines = Vec::new();
        for _ in 0..nl {
            if g.int(0u8..3) == 0 {
                lines.push(pkg_bad_line(g));
                continue;
            }
            let (name, version, relpath, payload) = pkgs[g.int(0usize..pkgs.len())].clone();
            let good = crate::sha256::sha256_hex(&payload);
            let (size, sha) = match g.int(0u8..=5) {
                0 => (payload.len() as u64 + 1, good),
                1 => (payload.len() as u64, "0".repeat(64)),
                _ => (payload.len() as u64, good),
            };
            let summary = match g.int(0u8..4) {
                0 => String::new(),
                1 => "a package".into(),
                2 => "with spaces".into(),
                _ => "sum".into(),
            };
            lines.push(format!("{name}|{version}|{size}|{sha}|{relpath}|{summary}"));
        }
        if g.int(0u8..3) == 0 {
            lines.push("# note".to_string());
        }
        repos.push(PkgRepo { origin, lines });
    }
    let ninst = g.int(0usize..=4);
    let mut installed = Vec::new();
    for _ in 0..ninst {
        let (name, version, _rp, payload) = pkgs[g.int(0usize..pkgs.len())].clone();
        match g.int(0u8..=6) {
            0 => installed.push(String::new()),
            1 => installed.push("garbage".into()),
            2 => installed.push("name|1.0".into()),
            3 => installed.push(format!("{name}|1.0|short")),
            4 => installed.push(format!("{name}|{version}|{}", crate::sha256::sha256_hex(&payload))),
            5 => installed.push(format!("{name}|0.0|{}", crate::sha256::sha256_hex(&payload))),
            _ => installed.push(format!("{name}|{version}|{}", "0".repeat(64))),
        }
    }
    // Cover the hash-mismatch install path: a zero-SHA entry (first for
    // its name) plus an installed line that attempts the reinstall.
    if g.int(0u8..2) == 0 {
        if let Some(r) = repos.first_mut() {
            r.lines.insert(
                0,
                format!("zq|9.9|{}|{}|{}|s", pkgs[0].3.len(), "0".repeat(64), pkgs[0].2),
            );
        }
        installed.push(format!("zq|0.0|{}", "0".repeat(64)));
    }
    let nprior = g.int(0usize..=2);
    let mut prior = Vec::new();
    for _ in 0..nprior {
        let name = match g.int(0u8..3) {
            0 => pkgs[0].0.clone(),
            1 => "Old".to_string(),
            _ => "keep".to_string(),
        };
        let content: Vec<u8> = (0..g.int(1usize..=8)).map(|_| g.int(b'A'..=b'Z')).collect();
        prior.push((name, content));
    }
    PkgCase { origins, repos, installed, prior }
}

fn shrink_pkg(c: &PkgCase, visitor: &mut dyn FnMut(PkgCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: PkgCase, visitor: &mut dyn FnMut(PkgCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if !c.repos.is_empty() {
        let mut m = c.clone();
        m.repos.pop();
        try_visit(m, visitor)?;
    }
    if let Some(r) = c.repos.first() {
        if !r.lines.is_empty() {
            let mut m = c.clone();
            m.repos[0].lines.pop();
            try_visit(m, visitor)?;
        }
        if r.origin.is_some() {
            let mut m = c.clone();
            m.repos[0].origin = None;
            try_visit(m, visitor)?;
        }
    }
    if !c.installed.is_empty() {
        let mut m = c.clone();
        m.installed.pop();
        try_visit(m, visitor)?;
    }
    if !c.prior.is_empty() {
        let mut m = c.clone();
        m.prior.pop();
        try_visit(m, visitor)?;
    }
    if let Some(o) = c.origins.first() {
        if !o.files.is_empty() {
            let mut m = c.clone();
            m.origins[0].files.pop();
            try_visit(m, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_pkg(c: &PkgCase, g: &mut Source) -> PkgCase {
    let mut m = c.clone();
    match g.int(0u8..=4) {
        0 => {
            if let Some(r) = m.repos.first_mut() {
                if r.lines.len() < 8 {
                    r.lines.push(pkg_bad_line(g));
                }
            }
        }
        1 => {
            if m.repos.len() < 4 {
                m.repos.push(PkgRepo { origin: Some("o0".into()), lines: Vec::new() });
            } else if let Some(r) = m.repos.first_mut() {
                r.origin = if r.origin.is_some() { None } else { Some("o0".into()) };
            }
        }
        2 => {
            if m.installed.len() < 8 {
                m.installed.push("garbage".into());
            }
        }
        3 => {
            if m.prior.len() < 4 {
                m.prior.push(("extra".into(), vec![b'x']));
            }
        }
        _ => {
            if let Some(r) = m.repos.last_mut() {
                if !r.lines.is_empty() {
                    r.lines.pop();
                }
            }
        }
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the pkg slice, shrinker/mutator attached.
pub fn pkg_gen() -> impl ephyra::Gen<Value = PkgCase> {
    gen_pkg.with_shrink(shrink_pkg).with_mutate(mutate_pkg).boxed()
}

// ---- nfscp XDR/RPC slice (A2-1163, ROCK-P2 `nfscp_xdr`) ----------------

pub const NFSCP_FH_LEN: usize = 32;
pub const NFSCP_IO: usize = 384;
pub const NFSCP_BUF: usize = 512;
pub const NFSCP_XDR_MAX_REPLIES: usize = 4;

/// NFSv2 client call under test (`apps/maux/nfscp.c`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum NfsOp {
    Portmap,
    Mount,
    Getattr,
    Lookup,
    Read,
    Write,
    Create,
}

impl NfsOp {
    pub fn name(self) -> &'static str {
        match self {
            NfsOp::Portmap => "portmap",
            NfsOp::Mount => "mount",
            NfsOp::Getattr => "getattr",
            NfsOp::Lookup => "lookup",
            NfsOp::Read => "read",
            NfsOp::Write => "write",
            NfsOp::Create => "create",
        }
    }
}

/// One scripted reply datagram in a call's receive sequence.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case", tag = "kind")]
pub enum NfsReply {
    /// Op-appropriate success reply (status 0, full body).
    Valid,
    /// Reply whose NFS/program status word is non-zero.
    NfsErr { st: u32 },
    /// Otherwise valid reply answering a different xid.
    Stale,
    /// `reply_stat = MSG_DENIED`.
    Denied,
    /// `accept_stat` non-zero.
    AcceptErr { st: u32 },
    /// Verifier length that overruns the datagram.
    BadVerifier,
    /// Prefix of a valid reply (truncation).
    Trunc { at: u16 },
    /// Deterministic garbage bytes.
    Garbage { seed: u8, len: u16 },
    /// Valid reply plus trailing bytes (the 512 B datagram caps it).
    Oversize,
    /// READ: declared count exceeds the bytes present.
    ShortData { count: u16 },
    /// No datagram arrives (timeout).
    Silent,
}

/// One NFSv2 call plus its scripted reply sequence.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct NfsCase {
    pub op: NfsOp,
    pub auth: bool,
    pub fh: Vec<u8>,
    pub name: String,
    pub dir: String,
    pub prog: u32,
    pub vers: u32,
    pub port: u16,
    pub offset: u32,
    pub data: Vec<u8>,
    pub read_count: u16,
    pub replies: Vec<NfsReply>,
}

impl NfsCase {
    pub fn in_support(&self) -> bool {
        self.fh.len() == NFSCP_FH_LEN
            && self.name.len() <= 128
            && self.dir.len() <= 600
            && self.data.len() <= NFSCP_BUF
            && self.read_count <= 600
            && self.replies.len() <= NFSCP_XDR_MAX_REPLIES
            && self.replies.iter().all(|r| match r {
                NfsReply::Trunc { at } => *at <= 600,
                NfsReply::Garbage { len, .. } => *len <= 600,
                NfsReply::ShortData { count } => *count <= 600,
                _ => true,
            })
    }

    pub fn size(&self) -> u64 {
        200 + self.replies.len() as u64 * 1000
            + self.data.len() as u64
            + self.name.len() as u64
            + self.dir.len() as u64
    }
}

const NFS_ST: &[u32] = &[2, 13, 17, 19, 20, 28, 30];
const NFS_ACC: &[u32] = &[1, 2, 3, 4];
const NFS_RPL_BYTES: &[u8] = &[0x00, 0x01, 0x02, 0x41, 0x7f, 0x80, 0xff];

fn gen_nfs_fh(g: &mut Source) -> Vec<u8> {
    (0..NFSCP_FH_LEN)
        .map(|_| if g.bool_with(0.6) { g.int(0u8..=255) } else { *g.pick(NFS_RPL_BYTES) })
        .collect()
}

fn gen_nfs_name(g: &mut Source) -> String {
    if g.bool_with(0.1) {
        "n".repeat(128)
    } else if g.bool_with(0.7) {
        g.pick(&["a", "b", "file.txt", "sub", "x_y", "dir.1"]).to_string()
    } else {
        let n = g.int(1usize..=12);
        (0..n).map(|_| (b'a' + g.int(0u8..26)) as char).collect()
    }
}

fn gen_nfs_dir(g: &mut Source) -> String {
    if g.bool_with(0.12) {
        format!("/{}", "d".repeat(599))
    } else {
        g.pick(&["/export", "/a/b", "/pub", "/very/deep/dir"]).to_string()
    }
}

fn gen_nfs_reply(g: &mut Source) -> NfsReply {
    match g.weighted(&[
        (30, 0u8),
        (6, 1),
        (10, 2),
        (4, 3),
        (4, 4),
        (4, 5),
        (10, 6),
        (8, 7),
        (6, 8),
        (6, 9),
        (4, 10),
    ]) {
        0 => NfsReply::Valid,
        1 => NfsReply::NfsErr { st: *g.pick(NFS_ST) },
        2 => NfsReply::Stale,
        3 => NfsReply::Denied,
        4 => NfsReply::AcceptErr { st: *g.pick(NFS_ACC) },
        5 => NfsReply::BadVerifier,
        6 => NfsReply::Trunc { at: *g.pick(&[0u16, 1, 2, 4, 8, 16, 40, 76, 100, 600]) },
        7 => NfsReply::Garbage { seed: g.int(0u8..=255), len: g.int(0u16..=64) },
        8 => NfsReply::Oversize,
        9 => NfsReply::ShortData { count: *g.pick(&[1u16, 4, 5, 100, 384, 500]) },
        _ => NfsReply::Silent,
    }
}

fn gen_nfs(g: &mut Source) -> NfsCase {
    let op = *g.weighted(&[
        (3, NfsOp::Portmap),
        (2, NfsOp::Mount),
        (2, NfsOp::Getattr),
        (3, NfsOp::Lookup),
        (3, NfsOp::Read),
        (3, NfsOp::Write),
        (2, NfsOp::Create),
    ]);
    let nr = if g.bool_with(0.25) {
        *g.pick(&[0usize, 1, 2, 4])
    } else {
        g.int(0usize..=NFSCP_XDR_MAX_REPLIES)
    };
    let data_len = if g.bool_with(0.4) {
        *g.pick(&[0usize, 1, 4, 64, 383, 384])
    } else {
        g.int(0usize..=200)
    };
    NfsCase {
        op,
        auth: g.bool_with(0.2),
        fh: gen_nfs_fh(g),
        name: gen_nfs_name(g),
        dir: gen_nfs_dir(g),
        prog: *g.pick(&[100000u32, 100003, 100005]),
        vers: g.int(1u32..=3),
        port: g.int(0u16..=65535),
        offset: if g.bool_with(0.5) {
            *g.pick(&[0u32, 1, 383, 384, 0xffff_ffff])
        } else {
            g.int(0u32..=4096)
        },
        data: (0..data_len)
            .map(|i| if g.bool_with(0.5) { i as u8 } else { g.int(0u8..=255) })
            .collect(),
        read_count: *g.pick(&[0u16, 1, 3, 4, 380, 383, 384, 500]),
        replies: (0..nr).map(|_| gen_nfs_reply(g)).collect(),
    }
}

fn shrink_nfs(c: &NfsCase, visitor: &mut dyn FnMut(NfsCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: NfsCase, visitor: &mut dyn FnMut(NfsCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.replies.len() {
        let mut cand = c.clone();
        cand.replies.remove(i);
        try_visit(cand, visitor)?;
    }
    for i in 0..c.replies.len() {
        let simp = match &c.replies[i] {
            NfsReply::Trunc { at } if *at != 0 => Some(NfsReply::Trunc { at: 0 }),
            NfsReply::Garbage { seed, .. } => Some(NfsReply::Garbage { seed: *seed, len: 0 }),
            NfsReply::ShortData { .. } => Some(NfsReply::ShortData { count: 1 }),
            NfsReply::Silent | NfsReply::Stale | NfsReply::Denied | NfsReply::BadVerifier | NfsReply::Oversize => {
                Some(NfsReply::Valid)
            }
            NfsReply::NfsErr { .. } | NfsReply::AcceptErr { .. } | NfsReply::Valid | NfsReply::Trunc { .. } => None,
        };
        if let Some(r) = simp {
            let mut cand = c.clone();
            cand.replies[i] = r;
            try_visit(cand, visitor)?;
        }
    }
    if !c.data.is_empty() {
        let mut cand = c.clone();
        cand.data.truncate(c.data.len() / 2);
        try_visit(cand, visitor)?;
        let mut cand = c.clone();
        cand.data.clear();
        try_visit(cand, visitor)?;
    }
    if c.name.len() > 1 {
        let mut cand = c.clone();
        cand.name = c.name[..1].to_string();
        try_visit(cand, visitor)?;
    }
    if c.dir.len() > 2 {
        let mut cand = c.clone();
        cand.dir = "/e".to_string();
        try_visit(cand, visitor)?;
    }
    if c.offset != 0 {
        let mut cand = c.clone();
        cand.offset = 0;
        try_visit(cand, visitor)?;
    }
    if c.read_count != 0 {
        let mut cand = c.clone();
        cand.read_count = 0;
        try_visit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_nfs(c: &NfsCase, g: &mut Source) -> NfsCase {
    let mut m = c.clone();
    match g.int(0u8..=3) {
        0 => {
            if !m.replies.is_empty() {
                let i = g.int(0..m.replies.len());
                m.replies[i] = match g.int(0u8..=2) {
                    0 => NfsReply::Stale,
                    1 => NfsReply::Trunc { at: 1 },
                    _ => NfsReply::Silent,
                };
            }
        }
        1 => {
            if !m.replies.is_empty() {
                let i = g.int(0..m.replies.len());
                m.replies[i] = NfsReply::Valid;
            }
        }
        2 => {
            m.data.push(0x5a);
        }
        _ => {
            m.offset = m.offset.wrapping_add(1);
        }
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the nfscp XDR slice, shrinker/mutator attached.
pub fn nfscp_xdr_gen() -> impl ephyra::Gen<Value = NfsCase> {
    gen_nfs.with_shrink(shrink_nfs).with_mutate(mutate_nfs).boxed()
}

// ---- msh redirection slice (A2-1163, ROCK-P2 `msh_redir`) ----------------

/// One redirection token in a child command line (`msh` grammar).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case", tag = "kind")]
pub enum MshRedir {
    /// `< file` (fd 0).
    In { file: u8 },
    /// `> file` / `>> file` (fd 1).
    Out { file: u8, append: bool },
    /// `N> file` / `N>> file`.
    FdOut { fd: u8, file: u8, append: bool },
    /// `N>&M`.
    Dup { fd: u8, src: u8 },
    /// `N<&M`.
    DupIn { fd: u8, src: u8 },
    /// `N>&-`.
    Close { fd: u8 },
}

/// A simple command word plus an ordered redirection list, and the
/// pipeline write end the child was spawned with (`out_fd`, -1 none).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MshCase {
    pub redirs: Vec<MshRedir>,
    pub out_fd: i8,
}

/// `msh` keeps at most `MAX_REDIR` (4) redirections in its parser; the
/// slice stays inside that supported arity (the >4 overwrite policy is
/// pinned separately and flagged in the A2-1163 report).
pub const MSH_MAX_REDIRS: usize = 4;
pub const MSH_FILES: usize = 4;

impl MshCase {
    pub fn in_support(&self) -> bool {
        self.redirs.len() <= MSH_MAX_REDIRS
            && self.out_fd >= -1
            && self.out_fd < 8
            && self.redirs.iter().all(|r| match r {
                MshRedir::In { file } | MshRedir::Out { file, .. } | MshRedir::FdOut { file, .. } => {
                    (*file as usize) < MSH_FILES
                }
                MshRedir::Dup { fd, src } | MshRedir::DupIn { fd, src } => *fd < 8 && *src < 8,
                MshRedir::Close { fd } => *fd < 8,
            })
    }

    pub fn size(&self) -> u64 {
        100 + self.redirs.len() as u64 * 50
    }
}

fn gen_msh_redir(g: &mut Source) -> MshRedir {
    match g.weighted(&[(4, 0u8), (6, 1), (4, 2), (7, 3), (2, 4), (3, 5)]) {
        0 => MshRedir::In { file: g.int(0u8..MSH_FILES as u8) },
        1 => MshRedir::Out { file: g.int(0u8..MSH_FILES as u8), append: g.bool() },
        2 => MshRedir::FdOut {
            fd: *g.pick(&[1u8, 2, 3]),
            file: g.int(0u8..MSH_FILES as u8),
            append: g.bool(),
        },
        3 => MshRedir::Dup { fd: g.int(0u8..=7), src: g.int(0u8..=7) },
        4 => MshRedir::DupIn { fd: g.int(0u8..=7), src: g.int(0u8..=7) },
        _ => MshRedir::Close { fd: g.int(0u8..=7) },
    }
}

fn gen_msh(g: &mut Source) -> MshCase {
    let n = if g.bool_with(0.3) {
        *g.pick(&[0usize, 1, 2, MSH_MAX_REDIRS])
    } else {
        g.int(0usize..=MSH_MAX_REDIRS)
    };
    let mut redirs: Vec<MshRedir> = (0..n).map(|_| gen_msh_redir(g)).collect();
    // Bias toward the A2-1158/A2-1160 shape: a file redirection followed by
    // `2>&1` (the dup must see the file, not the shell's stdout).
    if g.bool_with(0.35) {
        redirs = vec![
            MshRedir::Out { file: g.int(0u8..MSH_FILES as u8), append: g.bool() },
            MshRedir::Dup { fd: 2, src: 1 },
        ];
    }
    MshCase {
        redirs,
        out_fd: if g.bool_with(0.25) {
            *g.pick(&[-1i8, 0, 2, 3, 4])
        } else {
            -1
        },
    }
}

fn shrink_msh(c: &MshCase, visitor: &mut dyn FnMut(MshCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: MshCase, visitor: &mut dyn FnMut(MshCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.redirs.len() {
        let mut cand = c.clone();
        cand.redirs.remove(i);
        try_visit(cand, visitor)?;
    }
    for i in 0..c.redirs.len() {
        let simp = match c.redirs[i] {
            MshRedir::Out { file, append: true } => Some(MshRedir::Out { file, append: false }),
            MshRedir::FdOut { fd, file, append: true } => Some(MshRedir::FdOut { fd, file, append: false }),
            MshRedir::FdOut { file, append, .. } => Some(MshRedir::Out { file, append }),
            MshRedir::Dup { fd, .. } => Some(MshRedir::Dup { fd, src: 1 }),
            MshRedir::DupIn { fd, .. } => Some(MshRedir::Dup { fd, src: 1 }),
            MshRedir::Close { fd } => Some(MshRedir::Dup { fd, src: 1 }),
            MshRedir::In { .. } | MshRedir::Out { .. } => None,
        };
        if let Some(r) = simp {
            let mut cand = c.clone();
            cand.redirs[i] = r;
            try_visit(cand, visitor)?;
        }
    }
    if c.out_fd != -1 {
        let mut cand = c.clone();
        cand.out_fd = -1;
        try_visit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_msh(c: &MshCase, g: &mut Source) -> MshCase {
    let mut m = c.clone();
    match g.int(0u8..=3) {
        0 => {
            if !m.redirs.is_empty() {
                let i = g.int(0..m.redirs.len());
                m.redirs[i] = MshRedir::Dup { fd: 2, src: 1 };
            }
        }
        1 => {
            if m.redirs.len() < MSH_MAX_REDIRS {
                m.redirs.push(MshRedir::Out { file: g.int(0u8..MSH_FILES as u8), append: g.bool() });
            }
        }
        2 => {
            if !m.redirs.is_empty() {
                let i = g.int(0..m.redirs.len());
                m.redirs[i] = MshRedir::Out { file: g.int(0u8..MSH_FILES as u8), append: false };
            }
        }
        _ => {
            m.out_fd = if m.out_fd == -1 { 3 } else { -1 };
        }
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the msh redirection slice, shrinker/mutator attached.
pub fn msh_redir_gen() -> impl ephyra::Gen<Value = MshCase> {
    gen_msh.with_shrink(shrink_msh).with_mutate(mutate_msh).boxed()
}

// ---- prodoscp/fatcp image-parsing slice (A2-1169, ROCK-P2) --------------

/// Read-only image filesystem under test (`apps/maux/prodoscp.c`,
/// `apps/maux/fatcp.c`, read-only A2-1153).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum DfsKind {
    Prodos,
    Fat16,
    Fat32,
}

impl DfsKind {
    pub fn tool(self) -> &'static str {
        match self {
            DfsKind::Prodos => "prodoscp",
            DfsKind::Fat16 | DfsKind::Fat32 => "fatcp",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum DfsOp {
    Cat,
    Ls,
}

/// One file or subdirectory in the generated volume.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DfsFile {
    pub name: String,
    pub data: Vec<u8>,
    pub dir: bool,
    pub children: Vec<DfsFile>,
    /// Block/cluster indices to leave as sparse zero pointers (data reads
    /// as zeros; ProDOS `leaf(0)` / FAT missing clusters).
    pub holes: Vec<u16>,
}

/// A targeted corruption of the built image (`None`-free list).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case", tag = "kind")]
pub enum DfsFault {
    /// Cut the image after `sectors` 512-byte sectors.
    TruncateSectors { sectors: u16 },
    /// Flip one byte (`xor`).
    ByteFlip { at: u32, xor: u8 },
    /// Point the FAT chain `chain` at an earlier cluster (cycle).
    FatCycle { chain: u8 },
    /// Point the FAT chain `chain` at an out-of-range `target` cluster.
    FatOob { chain: u8, target: u16 },
    /// End the FAT chain `chain` before the file size is consumed.
    FatEarlyEoc { chain: u8 },
    /// Overwrite one BPB byte.
    BpbByte { off: u8, val: u8 },
    /// Point directory block `dir`'s next-block link at itself.
    ProdosDirLoop { dir: u8 },
    /// Break the volume directory header (entry length/count).
    ProdosBadHeader,
    /// Retarget one ProDOS index-block slot out of the image.
    ProdosIndexOob { index: u8, slot: u8 },
}

/// One `prodoscp`/`fatcp` invocation over a generated image.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DfsCase {
    pub kind: DfsKind,
    pub op: DfsOp,
    pub path: String,
    pub files: Vec<DfsFile>,
    pub fault: Option<DfsFault>,
}

pub const DFS_MAX_FILES: usize = 3;
pub const DFS_MAX_DATA: usize = 140_000; // pinned ProDOS tree case needs > 128 KiB
pub const SEC_DFS: usize = 512;

fn dfs_name_ok(kind: DfsKind, name: &str) -> bool {
    if name.is_empty() || name.len() > 15 {
        return false;
    }
    match kind {
        DfsKind::Prodos => !name.contains('/'),
        DfsKind::Fat16 | DfsKind::Fat32 => {
            let mut parts = name.splitn(2, '.');
            let base = parts.next().unwrap_or("");
            let ext = parts.next();
            if base.is_empty() || base.len() > 8 {
                return false;
            }
            if let Some(e) = ext {
                if e.is_empty() || e.len() > 3 {
                    return false;
                }
            }
            name.chars().all(|c| c == '.' || c.is_ascii_uppercase() || c.is_ascii_digit() || c == '_')
        }
    }
}

fn dfs_walk<'a>(files: &'a [DfsFile], out: &mut Vec<(String, &'a DfsFile)>) {
    for f in files {
        out.push((f.name.clone(), f));
        if f.dir && !f.children.is_empty() {
            let mut sub = Vec::new();
            dfs_walk(&f.children, &mut sub);
            for (n, ff) in sub {
                out.push((format!("{}/{}", f.name, n), ff));
            }
        }
    }
}

impl DfsFile {
    pub fn file(name: &str, data: Vec<u8>) -> Self {
        DfsFile { name: name.into(), data, dir: false, children: Vec::new(), holes: Vec::new() }
    }
    pub fn dir(name: &str, children: Vec<DfsFile>) -> Self {
        DfsFile { name: name.into(), data: Vec::new(), dir: true, children, holes: Vec::new() }
    }
}

impl DfsCase {
    pub fn in_support(&self) -> bool {
        fn files_ok(kind: DfsKind, files: &[DfsFile], depth: usize) -> bool {
            files.len() <= DFS_MAX_FILES
                && files.iter().all(|f| {
                    dfs_name_ok(kind, &f.name)
                        && f.data.len() <= DFS_MAX_DATA
                        && f.holes.len() <= 4
                        && f.holes.iter().all(|h| (*h as usize) < 1024)
                        && (!f.dir
                            || (depth < 2
                                && files_ok(kind, &f.children, depth + 1)
                                && f.children.iter().all(|c| !c.dir)))
                        && (f.dir || f.children.is_empty())
                })
        }
        let path_ok = self.path.split('/').all(|c| c.is_empty() || dfs_name_ok(self.kind, c));
        let fault_ok = match &self.fault {
            None => true,
            Some(DfsFault::TruncateSectors { sectors }) => *sectors <= 64,
            Some(DfsFault::ByteFlip { at, .. }) => *at <= 1 << 20,
            Some(DfsFault::FatCycle { .. })
            | Some(DfsFault::FatEarlyEoc { .. })
            | Some(DfsFault::ProdosDirLoop { .. })
            | Some(DfsFault::ProdosBadHeader) => true,
            Some(DfsFault::FatOob { target, .. }) => *target <= 65535,
            Some(DfsFault::BpbByte { .. }) => true,
            Some(DfsFault::ProdosIndexOob { .. }) => true,
        };
        files_ok(self.kind, &self.files, 0) && path_ok && fault_ok
    }

    pub fn size(&self) -> u64 {
        fn sum(files: &[DfsFile]) -> u64 {
            files
                .iter()
                .map(|f| 80 + f.name.len() as u64 + f.data.len() as u64 + f.holes.len() as u64 * 8 + sum(&f.children))
                .sum()
        }
        100 + sum(&self.files) + if self.fault.is_some() { 64 } else { 0 }
    }
}

const DFS_PRODOS_NAMES: &[&str] = &["HELLO", "A.TXT", "DATA.BIN", "MYDIR", "X"];
const DFS_FAT_NAMES: &[&str] = &["HELLO", "A.TXT", "DATA.BIN", "SUB", "X.BIN"];

fn gen_dfs_data(g: &mut Source) -> Vec<u8> {
    let n = *g.pick(&[0usize, 1, 2, 511, 512, 513, 700, 1024, 1536, 2048, 4096, DFS_MAX_DATA]);
    (0..n).map(|i| (i % 251) as u8 ^ g.int(0u8..=3)).collect()
}

fn gen_dfs_file(g: &mut Source, kind: DfsKind, depth: usize) -> DfsFile {
    let names = match kind {
        DfsKind::Prodos => DFS_PRODOS_NAMES,
        _ => DFS_FAT_NAMES,
    };
    let name = names[g.int(0..names.len())].to_string();
    let dir = depth == 0 && g.bool_with(0.25);
    let children = if dir {
        let n = g.int(0usize..=2);
        (0..n).map(|_| gen_dfs_file(g, kind, depth + 1)).collect()
    } else {
        Vec::new()
    };
    let data = if dir { Vec::new() } else { gen_dfs_data(g) };
    let holes = if data.len() > SEC_DFS && g.bool_with(0.3) {
        vec![g.int(0u16..=(data.len() / SEC_DFS).min(2) as u16)]
    } else {
        Vec::new()
    };
    DfsFile { name, data, dir, children, holes }
}

fn gen_dfs_fault(g: &mut Source, kind: DfsKind) -> DfsFault {
    match kind {
        DfsKind::Prodos => match g.int(0u8..=5) {
            0 => DfsFault::TruncateSectors { sectors: *g.pick(&[0u16, 1, 2, 4, 8, 16, 32]) },
            1 => DfsFault::ByteFlip { at: g.int(0u32..=8192), xor: *g.pick(&[1u8, 0x80, 0xff]) },
            // The step-guard mutation only bites on a directory walk, so
            // weight the volume-directory loop higher than the other faults.
            2 | 3 => DfsFault::ProdosDirLoop { dir: 0 },
            4 => DfsFault::ProdosBadHeader,
            _ => DfsFault::ProdosIndexOob { index: g.int(0u8..=3), slot: g.int(0u8..=255) },
        },
        _ => match g.int(0u8..=5) {
            // The bounds fault is the only one the FatNoBounds mutation turns
            // into observable extra output, so it gets half the FAT faults.
            0 | 1 | 2 => DfsFault::FatOob {
                chain: 0,
                // Inside the image padding, past the mounted cluster count
                // (FAT16 is >= 4110 clusters, FAT32 is exactly 64 for the
                // generator's small files): clean rejects, the mutation follows.
                target: if kind == DfsKind::Fat16 { 4113 } else { 67 },
            },
            3 => DfsFault::FatCycle { chain: 0 },
            4 => DfsFault::FatEarlyEoc { chain: 0 },
            _ => DfsFault::BpbByte { off: *g.pick(&[11u8, 13, 14, 16, 17, 32, 36, 44]), val: *g.pick(&[0u8, 1, 3, 0xff]) },
        },
    }
}

fn gen_dfs(g: &mut Source) -> DfsCase {
    let kind = *g.weighted(&[(4, DfsKind::Prodos), (3, DfsKind::Fat16), (3, DfsKind::Fat32)]);
    let nfiles = g.int(0usize..=DFS_MAX_FILES);
    let mut files: Vec<DfsFile> = (0..nfiles).map(|_| gen_dfs_file(g, kind, 0)).collect();
    let op = if g.bool_with(0.6) { DfsOp::Cat } else { DfsOp::Ls };
    let path = if op == DfsOp::Cat {
        let mut all = Vec::new();
        dfs_walk(&files, &mut all);
        let mut file_paths: Vec<String> =
            all.iter().filter(|(_, f)| !f.dir).map(|(p, _)| p.clone()).collect();
        if file_paths.is_empty() {
            files.push(DfsFile {
                name: "A.TXT".into(),
                data: gen_dfs_data(g),
                dir: false,
                children: Vec::new(),
                holes: Vec::new(),
            });
            file_paths.push(files.last().unwrap().name.clone());
        }
        file_paths[g.int(0..file_paths.len())].clone()
    } else {
        let mut all = Vec::new();
        dfs_walk(&files, &mut all);
        let mut dir_paths: Vec<String> = all.iter().filter(|(_, f)| f.dir).map(|(p, _)| p.clone()).collect();
        dir_paths.insert(0, String::new());
        dir_paths[g.int(0..dir_paths.len())].clone()
    };
    let mut fault = if g.bool_with(0.45) { Some(gen_dfs_fault(g, kind)) } else { None };
    let mut op = op;
    let mut path = path;
    // FAT chain faults only matter on a `cat` of the file whose chain was
    // faulted (chain 0 = first top-level non-empty file); anything else
    // would leave the fault unreachable and the search blind to it.
    if matches!(
        fault,
        Some(DfsFault::FatCycle { .. }) | Some(DfsFault::FatOob { .. }) | Some(DfsFault::FatEarlyEoc { .. })
    ) {
        match files.iter().find(|f| !f.dir && !f.data.is_empty()) {
            Some(f) => {
                path = f.name.clone();
                op = DfsOp::Cat;
            }
            None => fault = None,
        }
    }
    DfsCase { kind, op, path, files, fault }
}

fn shrink_dfs(c: &DfsCase, visitor: &mut dyn FnMut(DfsCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: DfsCase, visitor: &mut dyn FnMut(DfsCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.fault.is_some() {
        let mut cand = c.clone();
        cand.fault = None;
        try_visit(cand, visitor)?;
    }
    for i in 0..c.files.len() {
        let mut cand = c.clone();
        cand.files.remove(i);
        try_visit(cand, visitor)?;
    }
    for i in 0..c.files.len() {
        if !c.files[i].data.is_empty() {
            let mut cand = c.clone();
            cand.files[i].data.truncate(c.files[i].data.len() / 2);
            try_visit(cand, visitor)?;
        }
        if !c.files[i].holes.is_empty() {
            let mut cand = c.clone();
            cand.files[i].holes.clear();
            try_visit(cand, visitor)?;
        }
        if c.files[i].dir && !c.files[i].children.is_empty() {
            let mut cand = c.clone();
            cand.files[i].children.clear();
            try_visit(cand, visitor)?;
        }
    }
    if !c.path.is_empty() && c.op == DfsOp::Ls {
        let mut cand = c.clone();
        cand.path = String::new();
        try_visit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_dfs(c: &DfsCase, g: &mut Source) -> DfsCase {
    let mut m = c.clone();
    match g.int(0u8..=3) {
        0 => m.fault = Some(gen_dfs_fault(g, m.kind)),
        1 => m.fault = None,
        2 => {
            if let Some(f) = m.files.first_mut() {
                f.data.push(g.int(0u8..=255));
            }
        }
        _ => m.op = if m.op == DfsOp::Cat { DfsOp::Ls } else { DfsOp::Cat },
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the prodoscp/fatcp slice, shrinker/mutator attached.
pub fn prodoscp_fatcp_gen() -> impl ephyra::Gen<Value = DfsCase> {
    gen_dfs.with_shrink(shrink_dfs).with_mutate(mutate_dfs).boxed()
}

// ---- nfscp flow slice (A2-1178, ROCK-P2 `nfscp`) ------------------------

/// `nfscp` command under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum NfsCmd {
    Ls,
    Cat,
    Get,
    Put,
}

/// RPC whose first reply the mock server perturbs.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum NfsProc {
    Mount,
    Lookup,
    Getattr,
    Read,
    Readdir,
    Create,
    Write,
}

/// One targeted protocol perturbation (applied to the first matching reply).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case", tag = "kind")]
pub enum NfsFault {
    /// Cut the reply datagram to `at` bytes (>= 4 keeps the xid readable).
    Trunc { proc: NfsProc, at: u16 },
    /// Reply with a foreign xid and a differing but well-formed payload.
    Stale { proc: NfsProc },
    /// Non-zero NFS status in the reply.
    NfsErr { proc: NfsProc, status: u32 },
    /// Non-zero RPC accept status.
    AcceptErr { proc: NfsProc, status: u32 },
    /// MSG_DENIED reply.
    Denied { proc: NfsProc },
    /// Header-only reply (xid, REPLY, accepted) - "not a reply".
    Short { proc: NfsProc },
    /// READ declares `count` but sends `count - 1` data bytes.
    ReadCount { count: u32 },
    /// READDIR page whose cookie repeats the request cookie (`eof=0`),
    /// so the client's page loop must fail closed with "no progress".
    ReaddirCycle,
    /// READDIR entry cut mid-record (the cookie is missing).
    ReaddirTrunc,
    /// READDIR page ends after `value_follows=0` without the RFC 1094
    /// bool `eof` word.
    ReaddirNoEof,
    /// One advancing entry per reply with `eof=0` forever: the client's
    /// page guard must stop the stream (unit test only, never generated).
    ReaddirCap,
    /// No reply for the first `times` requests of `proc`.
    Drop { proc: NfsProc, times: u8 },
    /// MOUNT status word non-zero.
    MountErr { status: u32 },
}

/// One server-side file (slash-separated path, no leading slash).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct NfsBlob {
    pub path: String,
    pub data: Vec<u8>,
}

/// One `nfscp` invocation against the deterministic mock server.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct NfsFlowCase {
    pub cmd: NfsCmd,
    /// Remote argument (path for cat/get, dir for ls, remote for put).
    pub path: String,
    /// `put` local file content.
    pub local: Vec<u8>,
    pub files: Vec<NfsBlob>,
    pub fault: Option<NfsFault>,
    /// READDIR page limit (0 = the whole directory in one reply); a value
    /// below the entry count forces `eof=0` pages (A2-1182).
    pub readdir_page: u8,
    /// Use the portmapper (NFSCP_PMAP_PORT) instead of `-p mnt:nfs`.
    pub use_pmap: bool,
}

pub const NFS_FLOW_MAX_FILES: usize = 8;
pub const NFS_FLOW_MAX_DATA: usize = 4096;
pub const NFS_FLOW_MAX_PAGE: u8 = 3;

impl NfsFlowCase {
    fn readdir_fault(&self) -> bool {
        matches!(
            self.fault,
            Some(NfsFault::ReaddirCycle)
                | Some(NfsFault::ReaddirTrunc)
                | Some(NfsFault::ReaddirNoEof)
                | Some(NfsFault::ReaddirCap)
        )
    }
    /// The directory the `ls` would list has at least one entry (the
    /// mock's fallback name would otherwise fabricate one).
    fn listed_dir_has_entries(&self) -> bool {
        if self.path.is_empty() {
            !self.files.is_empty()
        } else {
            self.files
                .iter()
                .any(|f| f.path.starts_with(&format!("{}/", self.path)))
        }
    }
    pub fn in_support(&self) -> bool {
        self.files.len() <= NFS_FLOW_MAX_FILES
            && self.files.iter().all(|f| {
                !f.path.is_empty()
                    && f.path.len() <= 24
                    && !f.path.starts_with('/')
                    && f.path.split('/').count() <= 2
                    && f.data.len() <= NFS_FLOW_MAX_DATA
            })
            && self.local.len() <= NFS_FLOW_MAX_DATA
            && self.path.len() <= 24
            && !self.path.starts_with('/')
            && self.readdir_page <= NFS_FLOW_MAX_PAGE
            && (!self.readdir_fault()
                || (self.cmd == NfsCmd::Ls && self.listed_dir_has_entries()))
            && match &self.fault {
                None => true,
                Some(NfsFault::Trunc { at, .. }) => *at <= 600,
                Some(NfsFault::ReadCount { count }) => *count <= 4096,
                Some(NfsFault::Drop { times, .. }) => *times <= 5,
                _ => true,
            }
    }

    pub fn size(&self) -> u64 {
        120 + self.local.len() as u64
            + self.files.iter().map(|f| 40 + f.data.len() as u64).sum::<u64>()
            + if self.fault.is_some() { 60 } else { 0 }
            + if self.readdir_page != 0 { 8 } else { 0 }
    }
}

const NFS_FLOW_NAMES: &[&str] = &[
    "A.TXT", "B.BIN", "C.DAT", "D.LST", "E.TXT", "F.BIN", "G.DAT", "H.LST",
];
const NFS_FLOW_SUB: &[&str] = &["SUB/X.TXT", "SUB/Y.BIN"];

fn gen_flow_data(g: &mut Source) -> Vec<u8> {
    let n = *g.pick(&[0usize, 1, 5, 17, 100, 383, 384, 385, 512, 600, 1000, NFS_FLOW_MAX_DATA]);
    (0..n).map(|i| (i % 251) as u8).collect()
}

fn gen_flow_files(g: &mut Source) -> Vec<NfsBlob> {
    let n = g.int(1usize..=NFS_FLOW_MAX_FILES);
    let mut files: Vec<NfsBlob> = Vec::new();
    for i in 0..n {
        let path = if g.bool_with(0.3) {
            NFS_FLOW_SUB[g.int(0..NFS_FLOW_SUB.len())].to_string()
        } else {
            NFS_FLOW_NAMES[i % NFS_FLOW_NAMES.len()].to_string()
        };
        if files.iter().any(|f| f.path == path) {
            continue;
        }
        files.push(NfsBlob { path, data: gen_flow_data(g) });
    }
    if files.is_empty() {
        files.push(NfsBlob { path: "A.TXT".into(), data: gen_flow_data(g) });
    }
    files
}

fn flow_procs(cmd: NfsCmd) -> &'static [NfsProc] {
    match cmd {
        NfsCmd::Ls => &[NfsProc::Getattr, NfsProc::Readdir],
        NfsCmd::Cat | NfsCmd::Get => &[NfsProc::Lookup, NfsProc::Read],
        NfsCmd::Put => &[NfsProc::Lookup, NfsProc::Create, NfsProc::Write],
    }
}

fn gen_flow_fault(g: &mut Source, cmd: NfsCmd) -> NfsFault {
    let procs = flow_procs(cmd);
    let proc = procs[g.int(0..procs.len())];
    match g.weighted(&[
        (18u32, 0), // Stale: the xid-check mutation witness
        (10, 1),   // NfsErr
        (10, 2),  // Trunc
        (10, 3),   // ReadCount (bounds mutation witness)
        (8, 4),    // AcceptErr
        (6, 5),    // Denied
        (6, 6),    // Short
        (6, 7),  // Drop
        (6, 8),    // ReaddirCycle (non-advancing page)
        (4, 9),    // ReaddirNoEof (missing eof word)
        (4, 10),    // ReaddirTrunc (missing cookie)
    ]) {
        0 => NfsFault::Stale { proc },
        1 => NfsFault::NfsErr { proc, status: *g.pick(&[2u32, 13, 17, 19, 20, 28, 30]) },
        // `at` stays below the smallest reply (24-byte header + status), so
        // the truncation always actually cuts the datagram.
        2 => NfsFault::Trunc { proc, at: *g.pick(&[4u16, 8, 12, 20]) },
        3 => NfsFault::ReadCount { count: *g.pick(&[0u32, 1, 5, 9, 13, 100, 383, 384, 385, 500]) },
        4 => NfsFault::AcceptErr { proc, status: *g.pick(&[1u32, 2, 3]) },
        5 => NfsFault::Denied { proc },
        6 => NfsFault::Short { proc },
        7 => NfsFault::Drop { proc, times: *g.pick(&[1u8, 2, 3, 4]) },
        8 => NfsFault::ReaddirCycle,
        9 => NfsFault::ReaddirNoEof,
        _ => NfsFault::ReaddirTrunc,
    }
}

fn gen_flow(g: &mut Source) -> NfsFlowCase {
    let cmd = *g.weighted(&[
        (3, NfsCmd::Ls),
        (3, NfsCmd::Cat),
        (2, NfsCmd::Get),
        (3, NfsCmd::Put),
    ]);
    let files = gen_flow_files(g);
    let path = match cmd {
        NfsCmd::Ls => {
            if g.bool_with(0.3) {
                files.iter().find(|f| f.path.contains('/')).map(|f| f.path.split('/').next().unwrap().to_string()).unwrap_or_default()
            } else {
                String::new()
            }
        }
        NfsCmd::Cat | NfsCmd::Get => files[g.int(0..files.len())].path.clone(),
        NfsCmd::Put => {
            let base = files[g.int(0..files.len())].path.clone();
            let name = if g.bool_with(0.5) {
                base.rsplit('/').next().unwrap_or("A.TXT").to_string()
            } else {
                "NEW.TXT".to_string()
            };
            match base.rsplit_once('/') {
                Some((dir, _)) => format!("{dir}/{name}"),
                None => name,
            }
        }
    };
    let local = gen_flow_data(g);
    // A page limit below the entry count exercises the `eof=0` continuation
    // (the multi-datagram READDIR path).
    let readdir_page = if cmd == NfsCmd::Ls && files.len() > 1 && g.bool_with(0.5) {
        *g.pick(&[1u8, 2, 3])
    } else {
        0
    };
    let mut fault = if g.bool_with(0.45) { Some(gen_flow_fault(g, cmd)) } else { None };
    // The READDIR faults only exist on the `ls` path.
    if cmd != NfsCmd::Ls
        && matches!(
            fault,
            Some(NfsFault::ReaddirCycle)
                | Some(NfsFault::ReaddirTrunc)
                | Some(NfsFault::ReaddirNoEof)
                | Some(NfsFault::ReaddirCap)
        )
    {
        fault = None;
    }
    // The bounds-mutation witness only exists on a READ of an existing
    // file, and only the `count % 4 == 1` class differs: the client's
    // remaining-length check counts the XDR padding, so such a count
    // fails closed cleanly while the length-check mutation clamps and
    // accepts it. Normalize the draw to that class so the mutation always
    // has a generator witness.
    if let Some(NfsFault::ReadCount { count }) = fault {
        let ok = match cmd {
            NfsCmd::Cat | NfsCmd::Get => files.iter().any(|f| f.path == path),
            _ => false,
        };
        if ok {
            let base = count.min(384);
            let mut c = (base / 4) * 4 + 1;
            if c > 384 {
                c -= 4;
            }
            fault = Some(NfsFault::ReadCount { count: c });
        } else {
            fault = None;
        }
    }
    NfsFlowCase { cmd, path, local, files, fault, readdir_page, use_pmap: g.bool_with(0.3) }
}

fn shrink_flow(c: &NfsFlowCase, visitor: &mut dyn FnMut(NfsFlowCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: NfsFlowCase, visitor: &mut dyn FnMut(NfsFlowCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.fault.is_some() {
        let mut cand = c.clone();
        cand.fault = None;
        try_visit(cand, visitor)?;
    }
    if c.use_pmap {
        let mut cand = c.clone();
        cand.use_pmap = false;
        try_visit(cand, visitor)?;
    }
    if c.readdir_page != 0 {
        let mut cand = c.clone();
        cand.readdir_page = 0;
        try_visit(cand, visitor)?;
    }
    for i in 0..c.files.len() {
        let mut cand = c.clone();
        cand.files.remove(i);
        if !cand.files.is_empty() {
            try_visit(cand, visitor)?;
        }
    }
    for i in 0..c.files.len() {
        if !c.files[i].data.is_empty() {
            let mut cand = c.clone();
            cand.files[i].data.truncate(c.files[i].data.len() / 2);
            try_visit(cand, visitor)?;
        }
    }
    if !c.local.is_empty() {
        let mut cand = c.clone();
        cand.local.truncate(c.local.len() / 2);
        try_visit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_flow(c: &NfsFlowCase, g: &mut Source) -> NfsFlowCase {
    let mut m = c.clone();
    match g.int(0u8..=4) {
        0 => m.fault = Some(gen_flow_fault(g, m.cmd)),
        1 => m.fault = None,
        2 => m.files.push(NfsBlob { path: "Z.TXT".into(), data: vec![7; 8] }),
        3 => m.readdir_page = 0,
        _ => m.use_pmap = !m.use_pmap,
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the nfscp flow slice, shrinker/mutator attached.
pub fn nfscp_flow_gen() -> impl ephyra::Gen<Value = NfsFlowCase> {
    gen_flow.with_shrink(shrink_flow).with_mutate(mutate_flow).boxed()
}

// ---- A2-1183: chime_ay (the 6522 VIA -> AY-3-8910 bus-cycle oracle) ----

/// Which chime_core.h entry point one case drives.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ChimeAyOp {
    /// `chime_probe()` (the T1L-L presence probe).
    Probe,
    /// `chime_play()` (the docs/BRANDING.md nine-note sequence).
    Play,
    /// A generated `chime_ay_write(reg, val)` sequence.
    WriteSeq,
    /// `chime_boot(cmdline)` (probe + play unless the line says no).
    Boot,
    /// `chime_nochime(cmdline)` (the boot-option word matcher).
    Nochime,
}

pub const CHIME_AY_MAX_WRITES: usize = 4;
pub const CHIME_AY_CMDLINE_MAX: usize = 40;

/// One chime_ay scenario: the bus state it starts from, what runs, and
/// the randomized register/value or boot-line inputs.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ChimeAyCase {
    pub op: ChimeAyOp,
    /// Slot 4 present (Mockingboard) or floating.
    pub card: bool,
    /// The T1L-L byte the kernel armed T1 with (the probe restores it).
    pub t1_saved: u8,
    /// The AY control bus at entry: in reset (`0x00`) or idle (`0x04`).
    pub init_orb: u8,
    /// Port A (the AY data bus) at entry.
    pub init_ora: u8,
    /// The generated AY register number / value pairs (`WriteSeq`).
    pub writes: Vec<AyWrite>,
    /// The boot option line (`Boot`/`Nochime`).
    pub cmdline: String,
}

pub type AyWrite = (u8, u8);

impl ChimeAyCase {
    pub fn in_support(&self) -> bool {
        self.writes.len() <= CHIME_AY_MAX_WRITES
            && self.cmdline.len() <= CHIME_AY_CMDLINE_MAX
            && self
                .cmdline
                .bytes()
                .all(|b| b == b'\t' || (b' '..=b'~').contains(&b))
            && (self.init_orb == 0x00 || self.init_orb == 0x04)
    }

    pub fn size(&self) -> u64 {
        40 + self.writes.len() as u64 * 24
            + self.cmdline.len() as u64
            + if self.card { 4 } else { 0 }
            + if self.t1_saved != 0 { 2 } else { 0 }
            + if self.init_ora != 0 { 2 } else { 0 }
    }
}

/// The word pool the boot-line generator draws from: the option itself,
/// a realistic neighbour, and the near misses a substring check would
/// wrongly accept.
const CHIME_WORDS: &[&str] = &[
    "nochime",
    "nodrv=ssc",
    "timer=auto",
    "verbose",
    "quiet",
    "nochimex",
    "xnochime",
    "NOCHIME",
    "nochem",
    "nochime!",
];

fn gen_chime_cmdline(g: &mut Source) -> String {
    let n = g.int(0usize..=4);
    let mut words: Vec<&str> = Vec::new();
    let mut placed = false;
    for i in 0..n {
        let w = if !placed && (i == n - 1 || g.bool_with(0.55)) {
            placed = true;
            "nochime"
        } else {
            CHIME_WORDS[g.int(0..CHIME_WORDS.len())]
        };
        words.push(w);
    }
    let sep = if g.bool_with(0.2) { "\t" } else { " " };
    let mut s = words.join(sep);
    if !s.is_empty() {
        if g.bool_with(0.15) {
            s.insert(0, ' ');
        }
        if g.bool_with(0.15) {
            s.push(' ');
        }
    }
    s.truncate(CHIME_AY_CMDLINE_MAX);
    s
}

fn gen_chime_ay(g: &mut Source) -> ChimeAyCase {
    let op = *g.weighted(&[
        (2, ChimeAyOp::Probe),
        (3, ChimeAyOp::Play),
        (3, ChimeAyOp::WriteSeq),
        (2, ChimeAyOp::Boot),
        (2, ChimeAyOp::Nochime),
    ]);
    let writes = if op == ChimeAyOp::WriteSeq {
        let n = g.int(1usize..=CHIME_AY_MAX_WRITES);
        (0..n)
            .map(|_| (g.int(0u8..=0x0F), g.int(0u8..=0xFF)))
            .collect()
    } else {
        Vec::new()
    };
    let cmdline = if matches!(op, ChimeAyOp::Boot | ChimeAyOp::Nochime) {
        gen_chime_cmdline(g)
    } else {
        String::new()
    };
    ChimeAyCase {
        op,
        card: g.bool_with(0.6),
        t1_saved: *g.pick(&[0u8, 0xA5, 0x5A, 0xFF, 0x80, 0x01]),
        init_orb: *g.pick(&[0x00u8, 0x04]),
        init_ora: *g.pick(&[0u8, 0xFF, 0x80, 0x55, 0xAA]),
        writes,
        cmdline,
    }
}

fn shrink_chime_ay(
    c: &ChimeAyCase,
    visitor: &mut dyn FnMut(ChimeAyCase) -> ControlFlow<()>,
) -> ControlFlow<()> {
    let try_visit = |cand: ChimeAyCase,
                     visitor: &mut dyn FnMut(ChimeAyCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if !c.writes.is_empty() {
        let mut cand = c.clone();
        cand.writes.pop();
        try_visit(cand, visitor)?;
    }
    if !c.cmdline.is_empty() {
        let mut cand = c.clone();
        if let Some(cut) = cand.cmdline.rfind([' ', '\t']) {
            cand.cmdline.truncate(cut);
        } else {
            cand.cmdline.clear();
        }
        try_visit(cand, visitor)?;
        if c.cmdline.contains("nochime") {
            let mut cand = c.clone();
            cand.cmdline = "nochime".into();
            try_visit(cand, visitor)?;
        }
    }
    if c.t1_saved != 0 {
        let mut cand = c.clone();
        cand.t1_saved = 0;
        try_visit(cand, visitor)?;
    }
    if c.init_ora != 0 {
        let mut cand = c.clone();
        cand.init_ora = 0;
        try_visit(cand, visitor)?;
    }
    if c.card {
        let mut cand = c.clone();
        cand.card = false;
        try_visit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_chime_ay(c: &ChimeAyCase, g: &mut Source) -> ChimeAyCase {
    let mut m = c.clone();
    match g.int(0u8..=4) {
        0 => m.card = !m.card,
        1 => m.t1_saved = g.int(0u8..=0xFF),
        2 => m.init_ora = g.int(0u8..=0xFF),
        3 => {
            if m.op == ChimeAyOp::WriteSeq && !m.writes.is_empty() {
                let i = g.int(0..m.writes.len());
                m.writes[i] = (g.int(0u8..=0x0F), g.int(0u8..=0xFF));
            } else {
                m.cmdline = gen_chime_cmdline(g);
            }
        }
        _ => m.cmdline = gen_chime_cmdline(g),
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the chime_ay slice, shrinker/mutator attached.
pub fn chime_ay_gen() -> impl ephyra::Gen<Value = ChimeAyCase> {
    gen_chime_ay.with_shrink(shrink_chime_ay).with_mutate(mutate_chime_ay).boxed()
}

// ---- A2-1202: a2minix_populate (deterministic Minix v2 staging) ----

/// One staged host-tree node.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AmnKind {
    Dir,
    File,
    Symlink,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AmnNode {
    /// Slash-relative image path under the staged directory.
    pub path: String,
    pub kind: AmnKind,
    /// Regular-file content.
    pub data: Vec<u8>,
    /// POSIX permission bits (files and directories; symlinks are 0777).
    pub mode: u16,
    /// Symlink target.
    pub link: String,
}

/// One `a2minix populate` invocation: a bounded host tree plus the
/// staging flags that fix its image metadata.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AmnCase {
    pub nodes: Vec<AmnNode>,
    /// `--dest` ("" = the image root).
    pub dest: String,
    /// `--mode`: every regular file gets this mode.
    pub mode_override: Option<u16>,
    /// `--exec-aux`: gid/load address for files with an x-bit.
    pub exec_aux: Option<u16>,
    /// `--aux`: gid/load address for the rest.
    pub aux: Option<u16>,
    /// `--uid` for every node.
    pub uid: u16,
    /// `--mtime` for every node.
    pub mtime: u32,
}

pub const AMN_MAX_NODES: usize = 8;
pub const AMN_MAX_DATA: usize = 4096;
pub const AMN_NAME_MAX: usize = 30;

impl AmnCase {
    /// Every parent directory must be an explicit node, so the staged host
    /// tree and the image tree are exactly the case's nodes.
    pub fn parents_ok(&self) -> bool {
        self.nodes.iter().all(|n| {
            let parts: Vec<&str> = n.path.split('/').collect();
            (1..parts.len()).all(|i| {
                let parent = parts[..i].join("/");
                self.nodes
                    .iter()
                    .any(|m| m.path == parent && m.kind == AmnKind::Dir)
            })
        })
    }
    pub fn in_support(&self) -> bool {
        let n = self.nodes.len();
        if n == 0 || n > AMN_MAX_NODES {
            return false;
        }
        let mut seen = std::collections::BTreeSet::new();
        let node_ok = self.nodes.iter().all(|m| {
            let parts: Vec<&str> = m.path.split('/').collect();
            let name_ok = |s: &str| {
                !s.is_empty()
                    && s.len() <= AMN_NAME_MAX
                    && s != "."
                    && s != ".."
                    && s.bytes().all(|b| (0x21..=0x7e).contains(&b))
            };
            if parts.is_empty() || parts.len() > 3 || !parts.iter().all(|p| name_ok(p)) {
                return false;
            }
            if !seen.insert(m.path.clone()) {
                return false;
            }
            match m.kind {
                AmnKind::Dir => m.data.is_empty() && m.link.is_empty() && m.mode <= 0o7777,
                AmnKind::File => m.link.is_empty() && m.data.len() <= AMN_MAX_DATA && m.mode <= 0o7777,
                AmnKind::Symlink => {
                    !m.link.is_empty()
                        && m.link.len() <= 60
                        && m.link.bytes().all(|b| b != 0 && b != b'\n')
                        && m.mode <= 0o7777
                }
            }
        });
        if !node_ok || !self.parents_ok() {
            return false;
        }
        if !matches!(self.dest.as_str(), "" | "/opt/app" | "/a/b") {
            return false;
        }
        if let Some(m) = self.mode_override {
            if m > 0o7777 {
                return false;
            }
        }
        // The A2-593 rule: an executable file needs an explicit load
        // address, unless --mode clears the x-bit.
        let aux_ok = self.exec_aux.is_some() || self.aux.is_some();
        self.nodes.iter().all(|m| {
            if m.kind != AmnKind::File {
                return true;
            }
            let mode = self.mode_override.unwrap_or(m.mode);
            mode & 0o111 == 0 || aux_ok
        })
    }
    /// The write order the tool sorts to (image-path lexicographic).
    pub fn sorted_nodes(&self) -> Vec<&AmnNode> {
        let mut v: Vec<&AmnNode> = self.nodes.iter().collect();
        v.sort_by(|a, b| a.path.as_bytes().cmp(b.path.as_bytes()));
        v
    }
    /// Effective mode of a regular file (`--mode` overrides the host bits).
    pub fn file_mode(&self, m: &AmnNode) -> u16 {
        self.mode_override.unwrap_or(m.mode)
    }
    /// Expected gid/aux for a node.
    pub fn aux_of(&self, m: &AmnNode) -> u16 {
        match m.kind {
            AmnKind::File if self.file_mode(m) & 0o111 != 0 => {
                if let Some(a) = self.exec_aux {
                    a
                } else {
                    self.aux.unwrap_or(0)
                }
            }
            AmnKind::File => self.aux.unwrap_or(0),
            _ => 0,
        }
    }
    pub fn size(&self) -> u64 {
        80 + self.nodes.iter().map(|m| 40 + m.data.len() as u64 + m.link.len() as u64).sum::<u64>()
            + if self.mode_override.is_some() { 8 } else { 0 }
            + if self.exec_aux.is_some() { 8 } else { 0 }
            + if self.aux.is_some() { 8 } else { 0 }
            + if self.uid != 0 { 4 } else { 0 }
            + if self.mtime != 0 { 4 } else { 0 }
    }
}

const AMN_FILE_NAMES: &[&str] = &["a", "a!", "b", "b-", "c", "x.txt", "y.bin", "z~"];
const AMN_DIR_NAMES: &[&str] = &["d", "e", "sub"];

fn gen_amn_data(g: &mut Source) -> Vec<u8> {
    let n = *g.pick(&[0usize, 1, 5, 17, 100, 511, 512, 1023, 1024, 1025, 2048, AMN_MAX_DATA]);
    (0..n).map(|i| (i % 251) as u8).collect()
}

fn gen_amn_file(g: &mut Source, path: String) -> AmnNode {
    AmnNode {
        path,
        kind: AmnKind::File,
        data: gen_amn_data(g),
        mode: *g.pick(&[0o600u16, 0o644, 0o444, 0o755, 0o4755, 0o2755]),
        link: String::new(),
    }
}

fn gen_amn_dir(g: &mut Source, path: String) -> AmnNode {
    AmnNode {
        path,
        kind: AmnKind::Dir,
        data: Vec::new(),
        mode: *g.pick(&[0o700u16, 0o755, 0o1777]),
        link: String::new(),
    }
}

fn gen_amn(g: &mut Source) -> AmnCase {
    let mut nodes: Vec<AmnNode> = Vec::new();
    match g.int(0u8..=2) {
        // The ordering-sensitive shape: `d` sorts before `d!` before
        // `d/x` by image path, but a depth-first walk visits `d/x` before
        // `d!` (A2-1191's sort fixes the allocation order).
        0 => {
            nodes.push(gen_amn_dir(g, "d".into()));
            nodes.push(gen_amn_file(g, "d/x".into()));
            nodes.push(gen_amn_file(g, "d!".into()));
        }
        1 => {
            nodes.push(gen_amn_dir(g, "d".into()));
            nodes.push(gen_amn_dir(g, "d/sub".into()));
            nodes.push(gen_amn_file(g, "d/sub/f".into()));
            if g.bool_with(0.5) {
                let name = AMN_FILE_NAMES[g.int(0..AMN_FILE_NAMES.len())];
                nodes.push(gen_amn_file(g, format!("d/{name}")));
            }
        }
        _ => {
            for name in ["a", "a!", "b"] {
                if g.bool_with(0.8) {
                    nodes.push(gen_amn_file(g, name.into()));
                }
            }
        }
    }
    // Optional extras, still parent-consistent.
    if g.bool_with(0.35) && nodes.len() < AMN_MAX_NODES {
        let dir = if g.bool_with(0.5) {
            AMN_DIR_NAMES[g.int(0..AMN_DIR_NAMES.len())].to_string()
        } else {
            nodes
                .iter()
                .find(|m| m.kind == AmnKind::Dir)
                .map(|m| m.path.clone())
                .unwrap_or_else(|| AMN_DIR_NAMES[g.int(0..AMN_DIR_NAMES.len())].to_string())
        };
        if !nodes.iter().any(|m| m.path == dir) && nodes.len() + 1 <= AMN_MAX_NODES {
            nodes.push(gen_amn_dir(g, dir.clone()));
        }
        if nodes.len() < AMN_MAX_NODES {
            let name = AMN_FILE_NAMES[g.int(0..AMN_FILE_NAMES.len())];
            nodes.push(gen_amn_file(g, format!("{dir}/{name}")));
        }
    }
    if g.bool_with(0.2) && nodes.len() < AMN_MAX_NODES {
        let dir = nodes
            .iter()
            .find(|m| m.kind == AmnKind::Dir)
            .map(|m| m.path.clone());
        if let Some(dir) = dir {
            nodes.push(AmnNode {
                path: format!("{dir}/lnk"),
                kind: AmnKind::Symlink,
                data: Vec::new(),
                mode: 0o777,
                link: format!("../{dir}"),
            });
        }
    }
    nodes.sort_by(|a, b| a.path.cmp(&b.path));
    nodes.dedup_by(|a, b| a.path == b.path);
    let mut mode_override = if g.bool_with(0.3) {
        Some(*g.pick(&[0o600u16, 0o644, 0o755]))
    } else {
        None
    };
    let mut exec_aux = if g.bool_with(0.5) {
        Some(*g.pick(&[0x2000u16, 0x0800, 0x0000]))
    } else {
        None
    };
    let aux = if g.bool_with(0.4) { Some(*g.pick(&[0u16, 0x1234, 0xFFFF])) } else { None };
    // Keep the A2-593 rule satisfiable: if any effective file mode has an
    // x-bit and no aux was drawn, make it explicit.
    if exec_aux.is_none() && aux.is_none() {
        let needs = nodes.iter().any(|m| {
            m.kind == AmnKind::File && m.mode & 0o111 != 0 && mode_override.unwrap_or(m.mode) & 0o111 != 0
        });
        if needs {
            exec_aux = Some(0x2000);
        }
    }
    if mode_override == Some(0o600) && exec_aux.is_none() && aux.is_none() {
        mode_override = Some(0o644);
    }
    AmnCase {
        nodes,
        dest: (*g.pick(&["", "", "/opt/app", "/a/b"])).to_string(),
        mode_override,
        exec_aux,
        aux,
        uid: *g.pick(&[0u16, 0, 3, 7, 1000, 0xFFFF]),
        mtime: *g.pick(&[0u32, 0, 77, 1_000_000, 0xFFFF_FFFF]),
    }
}

fn shrink_amn(c: &AmnCase, visitor: &mut dyn FnMut(AmnCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: AmnCase,
                     visitor: &mut dyn FnMut(AmnCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    // Drop a leaf (or the last node), then simplify data/modes/flags.
    for i in 0..c.nodes.len() {
        let candidate_is_empty = c.nodes[i].kind == AmnKind::Dir
            && c.nodes.iter().any(|m| m.path.starts_with(&format!("{}/", c.nodes[i].path)));
        if candidate_is_empty {
            continue;
        }
        let mut cand = c.clone();
        cand.nodes.remove(i);
        try_visit(cand, visitor)?;
    }
    for i in 0..c.nodes.len() {
        if !c.nodes[i].data.is_empty() {
            let mut cand = c.clone();
            let half = cand.nodes[i].data.len() / 2;
            cand.nodes[i].data.truncate(half);
            try_visit(cand, visitor)?;
        }
    }
    for i in 0..c.nodes.len() {
        let canonical = if c.nodes[i].kind == AmnKind::Dir { 0o755 } else { 0o644 };
        if c.nodes[i].mode != canonical && c.nodes[i].kind != AmnKind::Symlink {
            let mut cand = c.clone();
            cand.nodes[i].mode = canonical;
            try_visit(cand, visitor)?;
        }
    }
    for (set, cand) in [
        (c.mode_override.is_some(), {
            let mut cand = c.clone();
            cand.mode_override = None;
            cand
        }),
        (c.exec_aux.is_some(), {
            let mut cand = c.clone();
            cand.exec_aux = None;
            cand
        }),
        (c.aux.is_some(), {
            let mut cand = c.clone();
            cand.aux = None;
            cand
        }),
        (c.uid != 0, {
            let mut cand = c.clone();
            cand.uid = 0;
            cand
        }),
        (c.mtime != 0, {
            let mut cand = c.clone();
            cand.mtime = 0;
            cand
        }),
        (!c.dest.is_empty(), {
            let mut cand = c.clone();
            cand.dest = String::new();
            cand
        }),
    ] {
        if set {
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_amn(c: &AmnCase, g: &mut Source) -> AmnCase {
    let mut m = c.clone();
    match g.int(0u8..=5) {
        0 => m.uid = g.int(0u16..=0xFFFF),
        1 => m.mtime = g.int(0u32..=0xFFFF_FFFF),
        2 => {
            m.exec_aux = Some(g.int(0u16..=0xFFFF));
            m.aux = Some(g.int(0u16..=0xFFFF));
        }
        3 => {
            if let Some(n) = m.nodes.iter_mut().find(|n| n.kind == AmnKind::File) {
                n.mode = *g.pick(&[0o600u16, 0o644, 0o755]);
            }
        }
        4 => {
            if !m.nodes.is_empty() {
                let i = g.int(0..m.nodes.len());
                if !m.nodes[i].data.is_empty() {
                    m.nodes[i].data[0] = g.int(0u8..=255);
                }
            }
        }
        _ => m.dest = (*g.pick(&["", "/opt/app", "/a/b"])).to_string(),
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2minix_populate slice, shrinker/mutator attached.
pub fn a2minix_populate_gen() -> impl ephyra::Gen<Value = AmnCase> {
    gen_amn.with_shrink(shrink_amn).with_mutate(mutate_amn).boxed()
}

// ---- A2-1208: bc_zpage (BC_ZPAGE stride-32 zero-page fill) ----

/// One `PRC_ZERO_PG` call: the image length fixes the fill page
/// (`dest = $0800 + len`), `seed` generates the dirty pattern the host
/// pre-loads over the whole `$0800..$0AFF` window (so the 16 bytes on
/// either side of the 256-byte page are guard sentinels), and `y` is the
/// caller's Y, which the fill must preserve.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BczCase {
    pub len: u16,
    pub seed: u8,
    pub y: u8,
}

/// The fill page must keep 16 guard bytes on both sides inside the
/// `$0800..$0AFF` (0x300-byte) pattern window.
pub const BCZ_MIN_LEN: u16 = 16;
pub const BCZ_MAX_LEN: u16 = 496;

impl BczCase {
    pub fn in_support(&self) -> bool {
        (BCZ_MIN_LEN..=BCZ_MAX_LEN).contains(&self.len)
    }
    pub fn size(&self) -> u64 {
        40 + self.len as u64 / 4
    }
}

fn gen_bcz(g: &mut Source) -> BczCase {
    let edge = *g.pick(&[
        16u16, 17, 31, 32, 33, 63, 64, 65, 128, 165, 200, 239, 240, 255, 256, 257, 300, 383, 480,
        495, 496,
    ]);
    let len = if g.bool_with(0.4) {
        g.int(BCZ_MIN_LEN..=BCZ_MAX_LEN)
    } else {
        edge
    };
    BczCase { len, seed: g.int(0u8..=255), y: g.int(0u8..=255) }
}

fn shrink_bcz(c: &BczCase, visitor: &mut dyn FnMut(BczCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: BczCase,
                     visitor: &mut dyn FnMut(BczCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.len != BCZ_MIN_LEN {
        let mut cand = c.clone();
        cand.len = BCZ_MIN_LEN;
        try_visit(cand, visitor)?;
    }
    if c.len > BCZ_MIN_LEN {
        let mut cand = c.clone();
        cand.len = (c.len / 2).max(BCZ_MIN_LEN);
        try_visit(cand, visitor)?;
    }
    if c.seed != 0 {
        let mut cand = c.clone();
        cand.seed = 0;
        try_visit(cand, visitor)?;
    }
    if c.y != 0 {
        let mut cand = c.clone();
        cand.y = 0;
        try_visit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_bcz(c: &BczCase, g: &mut Source) -> BczCase {
    let mut m = c.clone();
    match g.int(0u8..=2) {
        0 => m.len = g.int(BCZ_MIN_LEN..=BCZ_MAX_LEN),
        1 => m.seed = g.int(0u8..=255),
        _ => m.y = g.int(0u8..=255),
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the bc_zpage slice, shrinker/mutator attached.
pub fn bcz_gen() -> impl ephyra::Gen<Value = BczCase> {
    gen_bcz.with_shrink(shrink_bcz).with_mutate(mutate_bcz).boxed()
}

// ---- A2-1216: waitcore_childcount (K_PAR_NCHILD + PRC_WAIT_CORE) ----

/// One process-lifecycle operation against the model process table.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "op", rename_all = "snake_case")]
pub enum WccOp {
    /// fork/spawn: `child` (a free pid) becomes a live child of `parent`.
    Spawn { child: u8, parent: u8 },
    /// The process dies and becomes a zombie (still a counted child).
    Exit { pid: u8 },
    /// Its parent reaps the zombie (the slot frees; the count is NOT
    /// decremented -- the next wait's recount fixes it).
    Reap { pid: u8 },
    /// PRC_ADOPT: every child of a zombie parent is reparented to init
    /// (pid 1) through the same parent-write path, which increments the
    /// new parent's count.
    Adopt,
    /// Test injection: a stale-high `K_PAR_NCHILD[pid]` cell (>= 48).
    Plant { pid: u8, count: u8 },
    /// PRC_WAIT_CORE on `pid`: the count-zero fast path, else the full
    /// 47-cell scan with an exact recount at the end.
    Wait { pid: u8 },
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WccCase {
    pub ops: Vec<WccOp>,
}

pub const WCC_MAX_OPS: usize = 56;
pub const WCC_PIDS: u8 = 48;
/// The patch saturates the per-pid count at PCB_COUNT (48), not $FF.
pub const WCC_SAT: u8 = 48;

impl WccCase {
    pub fn in_support(&self) -> bool {
        self.ops.len() <= WCC_MAX_OPS
            && self.ops.iter().all(|op| match *op {
                WccOp::Spawn { child, parent } => child < WCC_PIDS && parent < WCC_PIDS,
                WccOp::Exit { pid } | WccOp::Reap { pid } | WccOp::Wait { pid } => pid < WCC_PIDS,
                WccOp::Plant { pid, count } => pid < WCC_PIDS && count >= WCC_SAT,
                WccOp::Adopt => true,
            })
    }
    pub fn size(&self) -> u64 {
        let w = |op: &WccOp| -> u64 {
            match op {
                WccOp::Spawn { .. } => 6,
                WccOp::Exit { .. } => 3,
                WccOp::Reap { .. } => 3,
                WccOp::Adopt => 2,
                WccOp::Plant { .. } => 4,
                WccOp::Wait { .. } => 3,
            }
        };
        self.ops.len() as u64 * 100 + self.ops.iter().map(w).sum::<u64>()
    }
}

fn gen_wcc_op(g: &mut Source) -> WccOp {
    let pid = g.int(0u8..WCC_PIDS);
    let pid2 = g.int(0u8..WCC_PIDS);
    match g.weighted(&[
        (4u32, 0), // spawn
        (2, 1),   // exit
        (2, 2),   // reap
        (2, 3),   // adopt
        (1, 4),   // plant
        (4, 5),   // wait
    ]) {
        0 => WccOp::Spawn { child: pid, parent: pid2 },
        1 => WccOp::Exit { pid },
        2 => WccOp::Reap { pid },
        3 => WccOp::Adopt,
        4 => WccOp::Plant { pid, count: *g.pick(&[48u8, 49, 100, 255]) },
        _ => WccOp::Wait { pid },
    }
}

fn gen_wcc(g: &mut Source) -> WccCase {
    // A third of the cases are the saturation/reparent shapes that pin the
    // bound and the adopt increment; the rest are random lifecycles.
    let mut ops: Vec<WccOp> = Vec::new();
    match g.int(0u8..=3) {
        0 => {
            // Saturation: a planted stale cell plus a child write.
            ops.push(WccOp::Plant { pid: 1, count: *g.pick(&[48u8, 255]) });
            ops.push(WccOp::Spawn { child: 2, parent: 1 });
            ops.push(WccOp::Wait { pid: 1 });
        }
        1 => {
            // Adopt: a zombie parent's children move to init.
            ops.push(WccOp::Spawn { child: 2, parent: 3 });
            ops.push(WccOp::Spawn { child: 4, parent: 3 });
            ops.push(WccOp::Exit { pid: 3 });
            ops.push(WccOp::Adopt);
            ops.push(WccOp::Wait { pid: 1 });
        }
        2 => {
            // PID reuse after a reap.
            ops.push(WccOp::Spawn { child: 5, parent: 1 });
            ops.push(WccOp::Exit { pid: 5 });
            ops.push(WccOp::Reap { pid: 5 });
            ops.push(WccOp::Spawn { child: 5, parent: 2 });
            ops.push(WccOp::Wait { pid: 1 });
            ops.push(WccOp::Wait { pid: 2 });
        }
        _ => {
            let n = g.int(1usize..=12);
            ops = (0..n).map(|_| gen_wcc_op(g)).collect();
        }
    }
    WccCase { ops }
}

fn shrink_wcc(c: &WccCase, visitor: &mut dyn FnMut(WccCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: WccCase,
                     visitor: &mut dyn FnMut(WccCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.ops.len() {
        let mut ops = c.ops.clone();
        ops.remove(i);
        try_visit(WccCase { ops }, visitor)?;
    }
    for i in 0..c.ops.len() {
        let mut v = c.clone();
        v.ops[i] = match v.ops[i] {
            WccOp::Spawn { child, parent } => WccOp::Spawn { child, parent },
            WccOp::Exit { pid } => WccOp::Exit { pid },
            WccOp::Reap { pid } => WccOp::Reap { pid },
            WccOp::Adopt => WccOp::Adopt,
            WccOp::Plant { pid, .. } => WccOp::Plant { pid, count: WCC_SAT },
            WccOp::Wait { pid } => WccOp::Wait { pid },
        };
        try_visit(v, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_wcc(c: &WccCase, g: &mut Source) -> WccCase {
    let mut m = c.clone();
    if m.ops.is_empty() {
        return m;
    }
    let i = g.int(0u64..m.ops.len() as u64) as usize;
    m.ops[i] = match m.ops[i] {
        WccOp::Spawn { child, .. } => WccOp::Spawn { child, parent: g.int(0u8..WCC_PIDS) },
        WccOp::Exit { pid } => WccOp::Exit { pid },
        WccOp::Reap { pid } => WccOp::Reap { pid },
        WccOp::Adopt => WccOp::Adopt,
        WccOp::Plant { pid, .. } => WccOp::Plant { pid, count: *g.pick(&[48u8, 255]) },
        WccOp::Wait { pid } => WccOp::Wait { pid },
    };
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the waitcore_childcount slice, shrinker/mutator attached.
pub fn wcc_gen() -> impl ephyra::Gen<Value = WccCase> {
    gen_wcc.with_shrink(shrink_wcc).with_mutate(mutate_wcc).boxed()
}

// ---- httpd_guestbook slice (A2-1220) ----

/// Upper bound on scripted operations per case.
pub const HGB_MAX_OPS: usize = 40;
/// Upper bound on one whole HTTP request (head + body).
pub const HGB_MAX_REQUEST: usize = 1700;
/// Upper bound on a planted guestbook file.
pub const HGB_MAX_SEED: usize = 1800;
/// Number of scenario counters for the /status and /metrics pages.
pub const HGB_SNAP: usize = 12;

/// One operation of an httpd_guestbook script.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum HttpdOp {
    /// One whole HTTP request, byte for byte.
    Request { bytes: Vec<u8> },
    /// Advance the wall clock (the 60 Hz tick count).
    Tick { ticks: u32 },
    /// Plant the mock guestbook file (arbitrary bytes).
    Seed { bytes: Vec<u8> },
}

/// A scripted HTTP session against the pinned `httpd_core.h`: a mock
/// guestbook file, a tick clock for the rate window, and the /status
/// counters. The reference model replays the same script.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HttpdCase {
    pub ticks0: u32,
    /// banks_total, banks_free, syscalls, switches, mli_reads,
    /// mli_writes, pipe_reads, pipe_writes, procs, serial_overruns,
    /// tmpfs_dirs, tmpfs_bytes. The `ticks0` clock is separate and is
    /// also what `snapshot().ticks` renders.
    pub snap: [u64; HGB_SNAP],
    pub seed: Vec<u8>,
    pub ops: Vec<HttpdOp>,
}

impl HttpdCase {
    pub fn in_support(&self) -> bool {
        self.ops.len() <= HGB_MAX_OPS
            && self.seed.len() <= HGB_MAX_SEED
            && self.ops.iter().all(|op| match op {
                HttpdOp::Request { bytes } => bytes.len() <= HGB_MAX_REQUEST,
                HttpdOp::Tick { .. } => true,
                HttpdOp::Seed { bytes } => bytes.len() <= HGB_MAX_SEED,
            })
    }
    pub fn size(&self) -> u64 {
        let mut w = self.seed.len() as u64 / 32;
        for op in &self.ops {
            w += match op {
                HttpdOp::Request { bytes } => 100 + bytes.len() as u64 / 16,
                HttpdOp::Tick { .. } => 2,
                HttpdOp::Seed { bytes } => 20 + bytes.len() as u64 / 32,
            };
        }
        w
    }
}

/// Byte pools for hostile form values: printable, metacharacters,
/// controls, high bytes, and percent escapes.
const HGB_POOL: &[u8] = b"aZ09 +-_.~%&=%<>&\"'\\;:/?#[]@!$()*,";
const HGB_CTRL: &[u8] = &[0x00, 0x01, 0x09, 0x0a, 0x0d, 0x1f, 0x7f, 0x80, 0xff];

fn hgb_bytes(g: &mut Source, n: usize, hostile: bool) -> Vec<u8> {
    let mut v = Vec::with_capacity(n);
    for _ in 0..n {
        if hostile && g.int(0u32..10) == 0 {
            v.push(*g.pick(HGB_CTRL));
        } else {
            v.push(*g.pick(HGB_POOL));
        }
    }
    v
}

/// One form value, percent-encoded as a browser would (some bytes
/// verbatim, some as `%XX`, spaces as `+` or `%20`).
fn hgb_value(g: &mut Source, n: usize, hostile: bool) -> Vec<u8> {
    let raw = hgb_bytes(g, n, hostile);
    let mut v = Vec::with_capacity(n * 3);
    for b in raw {
        match g.int(0u32..10) {
            0..=3 => v.push(b),
            4..=6 => v.extend_from_slice(format!("%{:02X}", b).as_bytes()),
            7 if b == b' ' => v.push(b'+'),
            8 => {
                if b == b'<' {
                    v.extend_from_slice(b"%3c");
                } else {
                    v.push(b);
                }
            }
            _ => v.push(b),
        }
    }
    v
}

fn hgb_req(method: &str, target: &str, version: &str, headers: &[(String, String)], body: &[u8]) -> Vec<u8> {
    let mut v = Vec::new();
    v.extend_from_slice(method.as_bytes());
    v.push(b' ');
    v.extend_from_slice(target.as_bytes());
    v.push(b' ');
    v.extend_from_slice(version.as_bytes());
    v.extend_from_slice(b"\r\n");
    for (k, val) in headers {
        v.extend_from_slice(k.as_bytes());
        v.extend_from_slice(b": ");
        v.extend_from_slice(val.as_bytes());
        v.extend_from_slice(b"\r\n");
    }
    v.extend_from_slice(b"\r\n");
    v.extend_from_slice(body);
    v
}

fn hgb_post_headers(g: &mut Source, body: &[u8]) -> Vec<(String, String)> {
    let mut h = Vec::new();
    match g.int(0u32..10) {
        0 => {} // no Content-Length
        1 => { // wrong length
            let l = g.int(0u32..(body.len() as u32 + 8));
            h.push(("Content-Length".into(), l.to_string()));
        }
        2 => h.push(("Content-Length".into(), "junk".into())),
        3 => h.push(("Content-Length".into(), "99999999999".into())),
        _ => h.push(("Content-Length".into(), body.len().to_string())),
    }
    match g.int(0u32..10) {
        0 => {}
        1 => h.push(("Content-Type".into(), "text/plain".into())),
        2 => h.push(("Content-Type".into(), "application/x-www-form-urlencoded; charset=utf-8".into())),
        _ => h.push(("Content-Type".into(), "application/x-www-form-urlencoded".into())),
    }
    if g.int(0u32..4) == 0 {
        let k = if g.int(0u32..2) == 0 { "X-Junk" } else { "x-junk" };
        h.push((k.into(), "junk".into()));
    }
    h
}

fn hgb_form(g: &mut Source, name: &[u8], msg: &[u8]) -> Vec<u8> {
    let mut v = Vec::new();
    v.extend_from_slice(b"name=");
    v.extend_from_slice(name);
    v.extend_from_slice(b"&message=");
    v.extend_from_slice(msg);
    v
}

fn hgb_line(g: &mut Source, n: usize, hostile: bool) -> Vec<u8> {
    let mut v = hgb_bytes(g, n, hostile);
    // keep some lines plausible entries; the hostile pool already
    // contains the metacharacters that matter
    if g.int(0u32..3) == 0 {
        v.extend_from_slice(b"tail");
    }
    v.push(b'\n');
    v
}

fn gen_httpd(g: &mut Source) -> HttpdCase {
    let mut snap = [0u64; HGB_SNAP];
    for s in snap.iter_mut() {
        *s = match g.int(0u32..8) {
            0 => 0,
            1 => 1,
            2 => g.int(0u64..10),
            3 => g.int(0u64..1000),
            4 => g.int(0u64..1_000_000),
            5 => g.int(0u64..=u32::MAX as u64),
            6 => u64::MAX - g.int(0u64..3),
            _ => g.int(0u64..=u32::MAX as u64),
        };
    }
    let ticks0 = g.int(0u32..1_000_000);
    let mut seed: Vec<u8> = match g.int(0u32..4) {
        0 => Vec::new(),
        1 => { let n = g.int(1usize..40); hgb_line(g, n, true) }
        2 => {
            let mut v = Vec::new();
            for _ in 0..g.int(1usize..8) {
                let n = g.int(1usize..60); v.extend(hgb_line(g, n, true));
            }
            v
        }
        _ => { let n = g.int(0usize..200); hgb_bytes(g, n, true) }
    };
    let mut ops: Vec<HttpdOp> = Vec::new();
    match g.int(0u32..9) {
        0 => {
            // GET /guestbook and /status with a hostile book.
            seed = {
                let mut v = Vec::new();
                for _ in 0..g.int(1usize..10) {
                    let n = g.int(1usize..80); v.extend(hgb_line(g, n, true));
                }
                v
            };
            ops.push(HttpdOp::Seed { bytes: seed.clone() });
            ops.push(HttpdOp::Request { bytes: hgb_req("GET", "/guestbook", "HTTP/1.0", &[], &[]) });
            ops.push(HttpdOp::Request { bytes: hgb_req("GET", "/status", "HTTP/1.1", &[], &[]) });
            ops.push(HttpdOp::Request { bytes: hgb_req("GET", "/", "HTTP/1.0", &[], &[]) });
            ops.push(HttpdOp::Request { bytes: hgb_req("HEAD", "/guestbook", "HTTP/1.0", &[], &[]) });
            ops.push(HttpdOp::Request { bytes: hgb_req("GET", "/metrics", "HTTP/1.0", &[], &[]) });
        }
        1 => {
            // A well-formed post with hostile encodings, then a GET.
            let n = g.int(1usize..26); let name = hgb_value(g, n, true);
            let m = g.int(1usize..66); let msg = hgb_value(g, m, true);
            let body = hgb_form(g, &name, &msg);
            let h = hgb_post_headers(g, &body);
            ops.push(HttpdOp::Seed { bytes: seed.clone() });
            ops.push(HttpdOp::Request { bytes: hgb_req("POST", "/guestbook", "HTTP/1.0", &h, &body) });
            ops.push(HttpdOp::Request { bytes: hgb_req("GET", "/guestbook", "HTTP/1.0", &[], &[]) });
        }
        2 => {
            // Malformed decoding shapes.
            let bodies: &[&[u8]] = &[
                b"name=&message=x",
                b"name=x&message=",
                b"name=x",
                b"message=x",
                b"name=x&message=y&name=z",
                b"name=x&message=y&message=z",
                b"name=x&x=y&message=z",
                b"name=x&message=%",
                b"name=x&message=%4",
                b"name=x&message=%41%",
                b"name=x&message=y%ZZ",
                b"name=x&message=y&",
                b"name=x=1&message=y",
                b"namelong=x&message=y",
                b"name=x&message=y&extra=",
                b"",
            ];
            let b = bodies[g.int(0usize..bodies.len())];
            let h = vec![
                ("Content-Length".to_string(), b.len().to_string()),
                ("Content-Type".to_string(), "application/x-www-form-urlencoded".to_string()),
            ];
            ops.push(HttpdOp::Request { bytes: hgb_req("POST", "/guestbook", "HTTP/1.0", &h, b) });
        }
        3 => {
            // Caps: near-full book, boundary sizes, oversized body.
            let target = g.int(1760usize..=HGB_MAX_SEED);
            seed = hgb_line(g, target.saturating_sub(1), true);
            if seed.len() > HGB_MAX_SEED {
                seed.truncate(HGB_MAX_SEED);
            }
            ops.push(HttpdOp::Seed { bytes: seed.clone() });
            let n = *g.pick(&[23usize, 24, 25, 63, 64, 65, 100]);
            let name = hgb_value(g, n.min(24), true);
            let msg = hgb_value(g, n, true);
            let body = hgb_form(g, &name, &msg);
            let h = vec![
                ("Content-Length".to_string(), body.len().to_string()),
                ("Content-Type".to_string(), "application/x-www-form-urlencoded".to_string()),
            ];
            ops.push(HttpdOp::Request { bytes: hgb_req("POST", "/guestbook", "HTTP/1.0", &h, &body) });
            // An oversized body (> 512) is refused before decode.
            let big = hgb_value(g, 600, false);
            let body = hgb_form(g, b"a", &big);
            let h = vec![
                ("Content-Length".to_string(), body.len().to_string()),
                ("Content-Type".to_string(), "application/x-www-form-urlencoded".to_string()),
            ];
            ops.push(HttpdOp::Request { bytes: hgb_req("POST", "/guestbook", "HTTP/1.0", &h, &body) });
        }
        4 => {
            // Route, parse and header hostility.
            let paths = ["/..", "/a/../b", "/../etc/passwd", "/nope", "/guestbook?x=1", "//", "/status%20x"];
            let p = paths[g.int(0usize..paths.len())];
            let m = *g.pick(&["GET", "PUT", "post", "PATCH", "HEAD", "GETX"]);
            let ver = *g.pick(&["HTTP/1.0", "HTTP/1.1", "HTTP/1", "HTTP/x.y", "junk"]);
            ops.push(HttpdOp::Request { bytes: hgb_req(m, p, ver, &[], &[]) });
            ops.push(HttpdOp::Request { bytes: hgb_req("POST", "/status", "HTTP/1.0", &[], b"name=a&message=b") });
            ops.push(HttpdOp::Request { bytes: hgb_req("POST", "/guestbook", "HTTP/1.0", &[("Content-Length".into(), "4".into())], b"name=a&message=b") });
        }
        5 => {
            // Rate window: several posts, some after a tick.
            let post = |g: &mut Source| {
                let n = g.int(1usize..10); let name = hgb_value(g, n, false);
                let m = g.int(1usize..30); let msg = hgb_value(g, m, false);
                let body = hgb_form(g, &name, &msg);
                hgb_req(
                    "POST",
                    "/guestbook",
                    "HTTP/1.0",
                    &[
                        ("Content-Length".to_string(), body.len().to_string()),
                        ("Content-Type".to_string(), "application/x-www-form-urlencoded".to_string()),
                    ],
                    &body,
                )
            };
            for _ in 0..g.int(5usize..10) {
                ops.push(HttpdOp::Request { bytes: post(g) });
                if g.int(0u32..4) == 0 {
                    ops.push(HttpdOp::Tick { ticks: *g.pick(&[1u32, 30, 60, 61, 120]) });
                }
            }
        }
        6 => {
            // Long/absent/garbled request lines.
            match g.int(0u32..4) {
                0 => {
                    let long = vec![b'a'; g.int(150usize..400)];
                    let mut r = b"GET /".to_vec();
                    r.extend_from_slice(&long);
                    r.extend_from_slice(b" HTTP/1.0\r\n\r\n");
                    ops.push(HttpdOp::Request { bytes: r });
                }
                1 => ops.push(HttpdOp::Request { bytes: b"GARBAGE".to_vec() }),
                2 => ops.push(HttpdOp::Request { bytes: hgb_req("GET", "/", "HTTP/1.0", &[], &[]) }),
                _ => { let n = g.int(1usize..120); ops.push(HttpdOp::Request { bytes: hgb_bytes(g, n, true) }) }
            }
        }
        7 => {
            // POST with a split/odd Content-Length and no body.
            let body = hgb_form(g, b"ab", b"cd");
            for l in ["0", "1", "3", "7", "1800", "99999999999", "junk", "-1"] {
                let h = vec![
                    ("Content-Length".to_string(), l.to_string()),
                    ("Content-Type".to_string(), "application/x-www-form-urlencoded".to_string()),
                ];
                ops.push(HttpdOp::Request { bytes: hgb_req("POST", "/guestbook", "HTTP/1.0", &h, &body) });
            }
        }
        _ => {
            let n = g.int(1usize..14);
            for _ in 0..n {
                match g.int(0u32..10) {
                    0 | 1 | 2 => ops.push(HttpdOp::Request {
                        bytes: hgb_req(
                            "GET",
                            *g.pick(&["/", "/status", "/guestbook", "/metrics", "/nope"]),
                            "HTTP/1.0",
                            &[],
                            &[],
                        ),
                    }),
                    3 | 4 => {
                        let n = g.int(0usize..12); let name = hgb_value(g, n, true);
                        let m = g.int(0usize..12); let msg = hgb_value(g, m, true);
                        let body = hgb_form(g, &name, &msg);
                        let h = hgb_post_headers(g, &body);
                        ops.push(HttpdOp::Request { bytes: hgb_req("POST", "/guestbook", "HTTP/1.0", &h, &body) });
                    }
                    5 => { let n = g.int(0usize..120); ops.push(HttpdOp::Seed { bytes: hgb_bytes(g, n, true) }) }
                    6 => ops.push(HttpdOp::Tick { ticks: *g.pick(&[1u32, 59, 60, 61]) }),
                    _ => { let n = g.int(1usize..80); ops.push(HttpdOp::Request { bytes: hgb_bytes(g, n, true) }) }
                }
            }
        }
    }
    ops.truncate(HGB_MAX_OPS);
    HttpdCase { ticks0, snap, seed, ops }
}

fn shrink_httpd(c: &HttpdCase, visitor: &mut dyn FnMut(HttpdCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: HttpdCase,
                     visitor: &mut dyn FnMut(HttpdCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.ops.len() {
        let mut ops = c.ops.clone();
        ops.remove(i);
        try_visit(HttpdCase { ops, ..c.clone() }, visitor)?;
    }
    if !c.seed.is_empty() {
        let mut v = c.clone();
        v.seed = v.seed[..v.seed.len() / 2].to_vec();
        try_visit(v, visitor)?;
    }
    for i in 0..c.ops.len() {
        let mut v = c.clone();
        v.ops[i] = match &v.ops[i] {
            HttpdOp::Request { bytes } => {
                let mut b = bytes.clone();
                b.truncate(b.len().saturating_sub(1 + b.len() / 2));
                HttpdOp::Request { bytes: b }
            }
            HttpdOp::Tick { .. } => HttpdOp::Tick { ticks: 0 },
            HttpdOp::Seed { bytes } => {
                let mut b = bytes.clone();
                b.truncate(b.len() / 2);
                HttpdOp::Seed { bytes: b }
            }
        };
        try_visit(v, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_httpd(c: &HttpdCase, g: &mut Source) -> HttpdCase {
    let mut m = c.clone();
    let mut touched = false;
    if !m.snap.is_empty() && g.int(0u32..4) == 0 {
        let i = g.int(0usize..HGB_SNAP);
        m.snap[i] = match g.int(0u32..3) {
            0 => 0,
            1 => g.int(0u64..=u32::MAX as u64),
            _ => g.int(0u64..100),
        };
        touched = true;
    }
    if !m.ops.is_empty() && g.int(0u32..4) != 0 {
        let i = g.int(0usize..m.ops.len());
        m.ops[i] = match &m.ops[i] {
            HttpdOp::Request { bytes } => {
                let mut b = bytes.clone();
                if b.is_empty() {
                    b.extend_from_slice(b"GET / HTTP/1.0\r\n\r\n");
                }
                b.truncate(HGB_MAX_REQUEST);
                match g.int(0u32..8) {
                    0 => b.push(*g.pick(HGB_POOL)),
                    1 => {
                        let j = g.int(0usize..b.len());
                        b[j] = *g.pick(HGB_POOL);
                    }
                    2 => {
                        let j = g.int(0usize..b.len());
                        let k = g.int(0u32..7); b[j] ^= 1 << k;
                    }
                    3 => b.truncate(g.int(1usize..b.len().max(2))),
                    4 => b.extend_from_slice(b"&name=z"),
                    5 => {
                        let j = g.int(0usize..b.len());
                        b.insert(j, b'%');
                    }
                    6 => {
                        let j = g.int(0usize..b.len());
                        b.insert(j, *g.pick(b"<>&\"'"));
                    }
                    _ => {
                        let j = g.int(0usize..b.len());
                        let ins: &[u8] = *g.pick(&[&b".."[..], b"HTTP/", b"name=", b"message="]);
                        b.splice(j..j, ins.iter().copied());
                    }
                }
                HttpdOp::Request { bytes: b }
            }
            HttpdOp::Tick { ticks } => HttpdOp::Tick {
                ticks: ticks.wrapping_add(*g.pick(&[1u32, 60, 3600])),
            },
            HttpdOp::Seed { bytes } => {
                let mut b = bytes.clone();
                if b.is_empty() {
                    b.extend_from_slice(b"a\n");
                }
                match g.int(0u32..4) {
                    0 => b.push(*g.pick(HGB_POOL)),
                    1 => {
                        let j = g.int(0usize..b.len());
                        b[j] = *g.pick(HGB_CTRL);
                    }
                    2 => {
                        let j = g.int(0usize..b.len());
                        b.insert(j, b'<');
                    }
                    _ => b.truncate(g.int(0usize..b.len()).max(1)),
                }
                b.truncate(HGB_MAX_SEED);
                HttpdOp::Seed { bytes: b }
            }
        };
        touched = true;
    }
    if (!touched || g.int(0u32..4) == 0) && m.ops.len() < HGB_MAX_OPS {
        m.ops.push(gen_httpd(g).ops.pop().unwrap_or(HttpdOp::Tick { ticks: 1 }));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the httpd_guestbook slice, shrinker/mutator attached.
pub fn httpd_gen() -> impl ephyra::Gen<Value = HttpdCase> {
    gen_httpd.with_shrink(shrink_httpd).with_mutate(mutate_httpd).boxed()
}

// ---- dirty_mount_fsck slice (A2-1226) ----

/// Upper bound on scripted operations per case.
pub const DMF_MAX_OPS: usize = 14;
/// The superblock magic field is at 1024+16, s_state at 1024+18.
pub const DMF_MAGIC_OFF: u32 = 1040;
pub const DMF_STATE_OFF: u32 = 1042;
/// The guest fsck CLI needs at least a full 1 KiB read at offset 1024.
pub const DMF_SB_END: u32 = 2048;

/// One operation of a dirty_mount_fsck script.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum DmfOp {
    /// Replace the /etc/rc.conf text (parsed by the pinned rc_conf.h).
    Conf { text: String },
    /// Set the Minix v2 s_state field (u16 LE at 1042).
    SetState(u16),
    /// Set the s_magic field (u16 LE at 1040).
    SetMagic(u16),
    /// Truncate the image (kept below the fsck CLI's superblock read).
    Truncate(u32),
    /// Poke one byte outside the checked metadata (zone 0 or superblock
    /// spare bytes); fsck never rewrites it, so it must survive.
    Poke { off: u32, val: u8 },
    /// Restore the base fixture image.
    Reset,
    /// Run `service fsck` once under the current conf and image.
    Run,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DmfCase {
    pub ops: Vec<DmfOp>,
}

impl DmfCase {
    pub fn in_support(&self) -> bool {
        if self.ops.len() > DMF_MAX_OPS {
            return false;
        }
        for op in &self.ops {
            match *op {
                DmfOp::Conf { ref text } => {
                    if text.len() > 400 {
                        return false;
                    }
                    for line in text.split('\n') {
                        if line.len() >= 160 {
                            return false;
                        }
                    }
                }
                DmfOp::SetState(_) | DmfOp::SetMagic(_) => {}
                DmfOp::Poke { off, .. } => {
                    let ok = off < 1024 || (1044..DMF_SB_END).contains(&off);
                    if !ok {
                        return false;
                    }
                }
                DmfOp::Truncate(len) => {
                    if len >= DMF_SB_END {
                        return false;
                    }
                }
                DmfOp::Reset => {}
                DmfOp::Run => {}
            }
        }
        true
    }
    pub fn size(&self) -> u64 {
        let mut w = 0u64;
        for op in &self.ops {
            w += match op {
                DmfOp::Conf { text } => 20 + text.len() as u64 / 4,
                DmfOp::SetState(_) | DmfOp::SetMagic(_) => 3,
                DmfOp::Truncate(_) => 4,
                DmfOp::Poke { .. } => 4,
                DmfOp::Reset => 2,
                DmfOp::Run => 5,
            };
        }
        w
    }
}

fn gen_dmf_conf(g: &mut Source) -> String {
    let mut lines: Vec<String> = Vec::new();
    let key_case = |g: &mut Source, k: &str| -> String {
        match g.int(0u32..4) {
            0 => k.to_string(),
            1 => k.to_ascii_lowercase(),
            _ => {
                let mut s = k.to_ascii_lowercase();
                let first = s.remove(0);
                s.insert(0, first.to_ascii_uppercase());
                s
            }
        }
    };
    let bool_val = |g: &mut Source| -> String {
        match g.int(0u32..12) {
            0 => "YES".into(),
            1 => "yes".into(),
            2 => "1".into(),
            3 => "true".into(),
            4 => "ON".into(),
            5 => "NO".into(),
            6 => "no".into(),
            7 => "0".into(),
            8 => "false".into(),
            9 => "off".into(),
            10 => "maybe".into(),
            _ => "".into(),
        }
    };
    let n = g.int(0usize..5);
    for _ in 0..n {
        match g.int(0u32..10) {
            0 => lines.push(format!("# comment {}", g.int(0u32..100))),
            1 => lines.push(String::new()),
            2 => {
                let k = key_case(g, "FSCK_ON_DIRTY");
                let v = bool_val(g);
                lines.push(format!("{k}={v}"));
            }
            3 => {
                let k = key_case(g, "FSCK_AUTO_REPAIR");
                let v = bool_val(g);
                lines.push(format!("{k}={v}"));
            }
            4 => {
                let k = key_case(g, "FSCK_IMAGE");
                let v = match g.int(0u32..6) {
                    0 => "/mnt/MINIX".to_string(),
                    1 => format!("/tmp/img{}", g.int(0u32..100)),
                    2 => "\"/tmp/quoted image\"".to_string(),
                    3 => "x".repeat(64 + g.int(0usize..8)),
                    4 => String::new(),
                    _ => "/mnt/MINIX".to_string(),
                };
                lines.push(format!("{k}={v}"));
            }
            5 => lines.push(format!("  {}  =  {}  ", key_case(g, "FSCK_ON_DIRTY"), bool_val(g))),
            6 => lines.push(format!("UNKNOWN_KEY={}", g.int(0u32..100))),
            7 => lines.push("FSCK_ON_DIRTY".to_string()), // no '=' -> parse error
            8 => lines.push("FSCK_IMAGE=".to_string()),
            _ => lines.push("DEFAULT_RUNLEVEL=2".to_string()),
        }
    }
    lines.join("\n")
}

fn gen_dmf(g: &mut Source) -> DmfCase {
    let mut ops: Vec<DmfOp> = Vec::new();
    match g.int(0u32..8) {
        0 => {
            // A clean volume with the hook on: silent.
            ops.push(DmfOp::Conf { text: "FSCK_ON_DIRTY=YES\nFSCK_AUTO_REPAIR=NO\nFSCK_IMAGE=/mnt/MINIX".into() });
            ops.push(DmfOp::Reset);
            ops.push(DmfOp::Run);
        }
        1 => {
            // Dirty state, read-only policy: warn, never write.
            let v = *g.pick(&[0u16, 2, 0x8000, 0xFFFF, 0x1234]);
            ops.push(DmfOp::Conf { text: "FSCK_ON_DIRTY=YES\nFSCK_AUTO_REPAIR=NO\nFSCK_IMAGE=/mnt/MINIX".into() });
            ops.push(DmfOp::SetState(v));
            ops.push(DmfOp::Run);
        }
        2 => {
            // Auto-repair, then the clean and idle follow-up runs.
            ops.push(DmfOp::Conf { text: "FSCK_ON_DIRTY=YES\nFSCK_AUTO_REPAIR=YES\nFSCK_IMAGE=/mnt/MINIX".into() });
            ops.push(DmfOp::SetState(*g.pick(&[0u16, 0x8000])));
            ops.push(DmfOp::Run);
            let n = g.int(1usize..3);
            for _ in 0..n {
                ops.push(DmfOp::Run);
            }
        }
        3 => {
            // Fail-closed: bad magic must never be written.
            let m = *g.pick(&[0u16, 0x1234, 0xFFFF, 0x2479]);
            ops.push(DmfOp::Conf { text: "FSCK_ON_DIRTY=YES\nFSCK_AUTO_REPAIR=YES\nFSCK_IMAGE=/mnt/MINIX".into() });
            ops.push(DmfOp::SetMagic(m));
            match g.int(0u32..3) {
                0 => {}
                1 => ops.push(DmfOp::SetState(0)),
                _ => ops.push(DmfOp::SetState(0x8000)),
            }
            ops.push(DmfOp::Run);
        }
        4 => {
            // A volume too short for the superblock read: operational rc.
            ops.push(DmfOp::Conf { text: "FSCK_ON_DIRTY=YES\nFSCK_AUTO_REPAIR=YES\nFSCK_IMAGE=/mnt/MINIX".into() });
            ops.push(DmfOp::Truncate(g.int(0u32..DMF_SB_END)));
            ops.push(DmfOp::Run);
        }
        5 => {
            // The hook off (or read-only): no spawn, no writes.
            let on = if g.int(0u32..3) == 0 { "NO" } else { "YES" };
            let auto = if on == "NO" { *g.pick(&["YES", "NO"]) } else { "NO" };
            ops.push(DmfOp::Conf { text: format!("FSCK_ON_DIRTY={on}\nFSCK_AUTO_REPAIR={auto}\nFSCK_IMAGE=/mnt/MINIX") });
            match g.int(0u32..3) {
                0 => ops.push(DmfOp::Reset),
                1 => ops.push(DmfOp::SetState(0)),
                _ => ops.push(DmfOp::SetMagic(0x1111)),
            }
            ops.push(DmfOp::Run);
        }
        6 => {
            // Conf hostility, then a run.
            let text = gen_dmf_conf(g);
            ops.push(DmfOp::Conf { text });
            if g.int(0u32..2) == 0 {
                ops.push(DmfOp::SetState(0));
            }
            ops.push(DmfOp::Run);
        }
        _ => {
            // Random script with canary pokes.
            for _ in 0..g.int(2usize..8) {
                match g.int(0u32..10) {
                    0 => {
                        let off = if g.int(0u32..2) == 0 {
                            g.int(0u32..1024)
                        } else {
                            g.int(1044u32..DMF_SB_END)
                        };
                        ops.push(DmfOp::Poke { off, val: g.int(0u8..=255) });
                    }
                    1 => ops.push(DmfOp::Reset),
                    2 => ops.push(DmfOp::SetState(*g.pick(&[0u16, 1, 0x8000]))),
                    3 => ops.push(DmfOp::SetMagic(*g.pick(&[0x2478u16, 0, 0x9999]))),
                    4 => ops.push(DmfOp::Truncate(g.int(0u32..DMF_SB_END))),
                    5 => ops.push(DmfOp::Conf { text: "FSCK_ON_DIRTY=YES\nFSCK_AUTO_REPAIR=YES".into() }),
                    6 => ops.push(DmfOp::Conf { text: gen_dmf_conf(g) }),
                    _ => ops.push(DmfOp::Run),
                }
            }
        }
    }
    if ops.len() > DMF_MAX_OPS {
        ops.truncate(DMF_MAX_OPS);
    }
    DmfCase { ops }
}

fn shrink_dmf(c: &DmfCase, visitor: &mut dyn FnMut(DmfCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: DmfCase,
                     visitor: &mut dyn FnMut(DmfCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.ops.len() {
        let mut ops = c.ops.clone();
        ops.remove(i);
        try_visit(DmfCase { ops }, visitor)?;
    }
    for i in 0..c.ops.len() {
        let mut v = c.clone();
        v.ops[i] = match &v.ops[i] {
            DmfOp::Conf { text } => DmfOp::Conf { text: text.chars().take(text.len() / 2).collect() },
            DmfOp::SetState(_) => DmfOp::SetState(0),
            DmfOp::SetMagic(_) => DmfOp::SetMagic(0),
            DmfOp::Truncate(_) => DmfOp::Truncate(0),
            DmfOp::Poke { off, .. } => DmfOp::Poke { off: *off, val: 0 },
            DmfOp::Reset => DmfOp::Reset,
            DmfOp::Run => DmfOp::Run,
        };
        try_visit(v, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_dmf(c: &DmfCase, g: &mut Source) -> DmfCase {
    let mut m = c.clone();
    if m.ops.is_empty() || g.int(0u32..3) == 0 {
        if m.ops.len() < DMF_MAX_OPS {
            m.ops.push(DmfOp::Run);
        }
    } else {
        let i = g.int(0usize..m.ops.len());
        m.ops[i] = match &m.ops[i] {
            DmfOp::Conf { text } => {
                let mut t = text.clone();
                match g.int(0u32..4) {
                    0 => t.push_str("\nFSCK_ON_DIRTY=maybe"),
                    1 => t.push_str("\nFSCK_IMAGE=zzzz"),
                    2 => t = t.replace("YES", "NO").replace("yes", "no"),
                    _ => {}
                }
                DmfOp::Conf { text: t }
            }
            DmfOp::SetState(_) => DmfOp::SetState(*g.pick(&[0u16, 2, 0x8000, 0xFFFF])),
            DmfOp::SetMagic(_) => DmfOp::SetMagic(*g.pick(&[0u16, 0x9999, 0x2478])),
            DmfOp::Truncate(_) => DmfOp::Truncate(g.int(0u32..DMF_SB_END)),
            DmfOp::Poke { off, .. } => {
                let at = if *off < 1024 {
                    g.int(0u32..1024)
                } else {
                    g.int(1044u32..DMF_SB_END)
                };
                DmfOp::Poke { off: at, val: g.int(0u8..=255) }
            }
            DmfOp::Reset => DmfOp::Reset,
            DmfOp::Run => DmfOp::Run,
        };
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the dirty_mount_fsck slice, shrinker/mutator attached.
pub fn dmf_gen() -> impl ephyra::Gen<Value = DmfCase> {
    gen_dmf.with_shrink(shrink_dmf).with_mutate(mutate_dmf).boxed()
}

// ---- fd_bitmap slice (A2-1232) ----

/// Upper bound on scripted operations per case.
pub const FD_MAX_OPS: usize = 20;
/// The per-pid FD bitmap is one byte per pid (PCB_COUNT+1 = 49).
pub const FD_PIDS: usize = 49;
/// Planted FD_COLS cells (aux bank 0) per case.
pub const FD_MAX_CELLS: usize = 16;

/// One operation of an fd_bitmap script.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum FdOp {
    /// K_CURPID = pid, then PRC_FND_FR_FD (lowest free fd 3..7).
    Find { pid: u8 },
    /// PRC_SET_FDOBJ: fd object = val (nonzero opens, zero closes).
    Set { fd: u8, pid: u8, val: u8 },
    /// PRC_GET_FDOBJ(src) then PRC_SET_FDOBJ(dst): a dup2-style copy.
    Dup { dfd: u8, dpid: u8, sfd: u8, spid: u8 },
}

/// A scripted FD-table session: a planted K_FD_BMAP, planted FD_COLS
/// cells (which may be deliberately inconsistent with the bitmap), and
/// the allocation/close/dup operations.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct FdCase {
    pub init_map: Vec<u8>,
    /// (pid, fd, value) written into FD_COLS before the script runs.
    pub init_cells: Vec<(u8, u8, u8)>,
    pub ops: Vec<FdOp>,
}

impl FdCase {
    pub fn in_support(&self) -> bool {
        self.ops.len() <= FD_MAX_OPS
            && self.init_map.len() == FD_PIDS
            && self.init_cells.len() <= FD_MAX_CELLS
            && self.init_cells.iter().all(|(pid, fd, _)| (*pid as usize) < FD_PIDS && *fd < 16)
            && self.ops.iter().all(|op| match *op {
                FdOp::Find { pid } => (pid as usize) < FD_PIDS,
                FdOp::Set { fd, pid, .. } => (pid as usize) < FD_PIDS && fd < 16,
                FdOp::Dup { dfd, dpid, sfd, spid } => {
                    (dpid as usize) < FD_PIDS && (spid as usize) < FD_PIDS && dfd < 16 && sfd < 16
                }
            })
    }
    pub fn size(&self) -> u64 {
        let mut w = self.init_cells.len() as u64 * 4;
        w += self.init_map.iter().filter(|b| **b != 0).count() as u64 * 2;
        for op in &self.ops {
            w += match op {
                FdOp::Find { .. } => 4,
                FdOp::Set { .. } => 6,
                FdOp::Dup { .. } => 8,
            };
        }
        w
    }
}

fn gen_fd_init(g: &mut Source, map: &mut [u8], cells: &mut Vec<(u8, u8, u8)>) {
    match g.int(0u32..5) {
        0 => {}
        1 => {
            // A random bitmap.
            for b in map.iter_mut() {
                *b = *g.pick(&[0u8, 0x03, 0x18, 0x38, 0xF8, 0xFF, 0x80, 0x88]);
            }
        }
        2 => {
            // Occupied cells with the bits never set (authority negative).
            for _ in 0..g.int(1usize..4) {
                cells.push((g.int(0u8..FD_PIDS as u8), g.int(3u8..8), *g.pick(&[7u8, 9, 0x80, 0xFF])));
            }
        }
        3 => {
            // Bits set with the cells empty (the completeness side).
            for _ in 0..g.int(1usize..4) {
                let pid = g.int(0u8..FD_PIDS as u8);
                map[pid as usize] |= 1 << g.int(3u32..8);
            }
        }
        _ => {
            // Both plantings, possibly inconsistent.
            for _ in 0..g.int(1usize..5) {
                let pid = g.int(0u8..FD_PIDS as u8);
                let fd = g.int(3u8..8);
                if g.int(0u32..2) == 0 {
                    map[pid as usize] |= 1 << fd;
                }
                cells.push((pid, fd, *g.pick(&[0u8, 1, 9, 0x80])));
            }
        }
    }
}

fn gen_fdcase(g: &mut Source) -> FdCase {
    let mut map = vec![0u8; FD_PIDS];
    let mut cells: Vec<(u8, u8, u8)> = Vec::new();
    let mut ops: Vec<FdOp> = Vec::new();
    gen_fd_init(g, &mut map, &mut cells);
    match g.int(0u32..7) {
        0 => {
            // Allocate, find, close, find, on several pids.
            let pid = g.int(0u8..FD_PIDS as u8);
            ops.push(FdOp::Find { pid });
            ops.push(FdOp::Set { fd: *g.pick(&[3u8, 4, 5, 6, 7]), pid, val: *g.pick(&[1u8, 9, 0x80]) });
            ops.push(FdOp::Find { pid });
            ops.push(FdOp::Set { fd: 3, pid, val: 0 });
            ops.push(FdOp::Find { pid });
        }
        1 => {
            // Cross-pid isolation: the same fd on two pids.
            let a = g.int(0u8..FD_PIDS as u8);
            let b = g.int(0u8..FD_PIDS as u8);
            let fd = g.int(3u8..8);
            ops.push(FdOp::Set { fd, pid: a, val: 9 });
            ops.push(FdOp::Set { fd, pid: b, val: 7 });
            ops.push(FdOp::Find { pid: a });
            ops.push(FdOp::Find { pid: b });
            ops.push(FdOp::Set { fd, pid: a, val: 0 });
            ops.push(FdOp::Find { pid: a });
            ops.push(FdOp::Find { pid: b });
        }
        2 => {
            // Exhaustion: fill 3..7, find none, free one, find it.
            let pid = g.int(0u8..FD_PIDS as u8);
            let free = g.int(3u8..8);
            for fd in 3u8..8 {
                if fd != free {
                    ops.push(FdOp::Set { fd, pid, val: 9 });
                }
            }
            ops.push(FdOp::Find { pid });
            ops.push(FdOp::Set { fd: free, pid, val: 0 });
            ops.push(FdOp::Find { pid });
        }
        3 => {
            // dup2-style copies across pids.
            let spid = g.int(0u8..FD_PIDS as u8);
            let dpid = g.int(0u8..FD_PIDS as u8);
            let sfd = g.int(0u8..8);
            let dfd = g.int(0u8..8);
            ops.push(FdOp::Set { fd: sfd, pid: spid, val: *g.pick(&[7u8, 9, 0x80]) });
            ops.push(FdOp::Dup { dfd, dpid, sfd, spid });
            ops.push(FdOp::Find { pid: dpid });
            ops.push(FdOp::Dup { dfd: sfd, dpid: spid, sfd: dfd, spid: dpid });
            ops.push(FdOp::Find { pid: spid });
        }
        4 => {
            // fd 0..2 are ignored by the scan; fd 8..15 skip the bitmap.
            let pid = g.int(0u8..FD_PIDS as u8);
            ops.push(FdOp::Set { fd: g.int(0u8..3), pid, val: 9 });
            ops.push(FdOp::Find { pid });
            ops.push(FdOp::Set { fd: g.int(8u8..16), pid, val: 9 });
            ops.push(FdOp::Find { pid });
            ops.push(FdOp::Set { fd: 7, pid, val: 5 });
            ops.push(FdOp::Find { pid });
        }
        5 => {
            // Random mixed ops.
            for _ in 0..g.int(3usize..10) {
                match g.int(0u32..3) {
                    0 => ops.push(FdOp::Find { pid: g.int(0u8..FD_PIDS as u8) }),
                    1 => ops.push(FdOp::Set {
                        fd: g.int(0u8..16),
                        pid: g.int(0u8..FD_PIDS as u8),
                        val: *g.pick(&[0u8, 1, 9, 0x80, 0xFF]),
                    }),
                    _ => ops.push(FdOp::Dup {
                        dfd: g.int(0u8..16),
                        dpid: g.int(0u8..FD_PIDS as u8),
                        sfd: g.int(0u8..16),
                        spid: g.int(0u8..FD_PIDS as u8),
                    }),
                }
            }
        }
        _ => {
            // The authority negative control, then an allocation.
            let pid = g.int(0u8..FD_PIDS as u8);
            cells.push((pid, g.int(3u8..8), *g.pick(&[9u8, 0xFF])));
            ops.push(FdOp::Find { pid });
            ops.push(FdOp::Set { fd: 7, pid, val: *g.pick(&[9u8, 0]) });
            ops.push(FdOp::Find { pid });
        }
    }
    ops.truncate(FD_MAX_OPS);
    FdCase { init_map: map, init_cells: cells, ops }
}

fn shrink_fd(c: &FdCase, visitor: &mut dyn FnMut(FdCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: FdCase,
                     visitor: &mut dyn FnMut(FdCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.ops.len() {
        let mut ops = c.ops.clone();
        ops.remove(i);
        try_visit(FdCase { ops, ..c.clone() }, visitor)?;
    }
    if !c.init_cells.is_empty() {
        let mut v = c.clone();
        v.init_cells.pop();
        try_visit(v, visitor)?;
    }
    if c.init_map.iter().any(|b| *b != 0) {
        let mut v = c.clone();
        let i = v.init_map.iter().position(|b| *b != 0).unwrap();
        v.init_map[i] = 0;
        try_visit(v, visitor)?;
    }
    for i in 0..c.ops.len() {
        let mut v = c.clone();
        v.ops[i] = match v.ops[i] {
            FdOp::Find { pid } => FdOp::Find { pid },
            FdOp::Set { fd, pid, .. } => FdOp::Set { fd, pid, val: 0 },
            FdOp::Dup { dfd, dpid, sfd, spid } => FdOp::Dup { dfd, dpid, sfd, spid },
        };
        try_visit(v, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_fd(c: &FdCase, g: &mut Source) -> FdCase {
    let mut m = c.clone();
    if !m.ops.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.ops.len());
        m.ops[i] = match m.ops[i] {
            FdOp::Find { .. } => FdOp::Find { pid: g.int(0u8..FD_PIDS as u8) },
            FdOp::Set { pid, .. } => FdOp::Set {
                fd: g.int(0u8..16),
                pid,
                val: *g.pick(&[0u8, 9, 0x80]),
            },
            FdOp::Dup { dpid, spid, .. } => FdOp::Dup {
                dfd: g.int(0u8..16),
                dpid,
                sfd: g.int(0u8..16),
                spid,
            },
        };
    } else if m.ops.len() < FD_MAX_OPS {
        m.ops.push(gen_fdcase(g).ops.pop().unwrap_or(FdOp::Find { pid: 1 }));
    }
    if !m.init_cells.is_empty() && g.int(0u32..4) == 0 {
        let i = g.int(0usize..m.init_cells.len());
        m.init_cells[i] = (m.init_cells[i].0, m.init_cells[i].1, g.int(0u8..=255));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the fd_bitmap slice, shrinker/mutator attached.
pub fn fd_gen() -> impl ephyra::Gen<Value = FdCase> {
    gen_fdcase.with_shrink(shrink_fd).with_mutate(mutate_fd).boxed()
}

// ---- dirty_cycle slice (A2-1236) ----

/// Upper bound on scripted operations per case.
pub const DC_MAX_OPS: usize = 24;
/// Upper bound on one file's data.
pub const DC_DATA_MAX: usize = 48;
/// File names are single digits 1..=8 (`/f<name>`).
pub const DC_NAMES: u8 = 8;

/// One operation of a dirty_cycle script (the minix_rw lifecycle).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum DcOp {
    /// Raw byte poke into the image (superblock magic/state fields only).
    Poke { off: u32, val: u8 },
    /// Set the A2-902 clock (Unix seconds; the top byte 0 = no clock).
    Now { t: u32 },
    /// mx_mount_rw the image.
    Mount,
    /// create + write one file.
    MkFile { name: u8, data: Vec<u8> },
    /// mx_sync (flush all + write s_state = 1).
    Sync,
    /// Unclean unmount: abandon the cache without syncing.
    Drop,
    /// Look a file up and read its whole content.
    Cat { name: u8 },
    /// Look a file up and read its inode times.
    Stat { name: u8 },
    /// Run the pinned guest fsck (read-only) over the image.
    Fsck,
    /// Run the pinned guest fsck repair over the image.
    Repair,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DcCase {
    pub ops: Vec<DcOp>,
}

impl DcCase {
    pub fn in_support(&self) -> bool {
        if self.ops.len() > DC_MAX_OPS {
            return false;
        }
        // Pokes are pre-mount fixtures: while mounted, the fs superblock
        // cache owns zone 1 and overwrites the poke on its next flush.
        let mut mounted = false;
        for op in &self.ops {
            match *op {
                DcOp::Poke { off, .. } => {
                    if mounted || !(1040..=1043).contains(&off) {
                        return false;
                    }
                }
                DcOp::Now { .. } | DcOp::Sync | DcOp::Fsck | DcOp::Repair => {}
                DcOp::Mount => mounted = true,
                DcOp::Drop => mounted = false,
                DcOp::MkFile { ref data, name } => {
                    if !(name >= 1 && name <= DC_NAMES && data.len() <= DC_DATA_MAX) {
                        return false;
                    }
                }
                DcOp::Cat { name } | DcOp::Stat { name } => {
                    if !(name >= 1 && name <= DC_NAMES) {
                        return false;
                    }
                }
            }
        }
        true
    }
    pub fn size(&self) -> u64 {
        let mut w = 0u64;
        for op in &self.ops {
            w += match op {
                DcOp::Poke { .. } => 3,
                DcOp::Now { .. } => 3,
                DcOp::Mount | DcOp::Drop => 3,
                DcOp::MkFile { data, .. } => 6 + data.len() as u64 / 4,
                DcOp::Sync => 4,
                DcOp::Cat { .. } | DcOp::Stat { .. } => 4,
                DcOp::Fsck | DcOp::Repair => 5,
            };
        }
        w
    }
}

fn dc_file(g: &mut Source) -> (u8, Vec<u8>) {
    let name = g.int(1u8..=DC_NAMES);
    let n = g.int(0usize..=DC_DATA_MAX);
    let data: Vec<u8> = (0..n).map(|_| g.int(0u8..=255)).collect();
    (name, data)
}

fn gen_dc(g: &mut Source) -> DcCase {
    let mut ops: Vec<DcOp> = Vec::new();
    match g.int(0u32..8) {
        0 => {
            // A clean lifecycle: write, sync, drop, remount, read back.
            let (name, data) = dc_file(g);
            ops.push(DcOp::Now { t: g.int(1u32..0x7F00_0000) });
            ops.push(DcOp::Mount);
            ops.push(DcOp::MkFile { name, data });
            ops.push(DcOp::Sync);
            ops.push(DcOp::Drop);
            ops.push(DcOp::Mount);
            ops.push(DcOp::Cat { name });
            ops.push(DcOp::Drop);
        }
        1 => {
            // An unclean shutdown: the dirty mark must survive the crash.
            let (name, data) = dc_file(g);
            ops.push(DcOp::Mount);
            ops.push(DcOp::MkFile { name, data });
            ops.push(DcOp::Drop);
            ops.push(DcOp::Fsck);
            ops.push(DcOp::Repair);
            ops.push(DcOp::Fsck);
            ops.push(DcOp::Mount);
            ops.push(DcOp::Sync);
            ops.push(DcOp::Drop);
            ops.push(DcOp::Fsck);
        }
        2 => {
            // Poked dirty/corrupt s_state values, then the boot check.
            ops.push(DcOp::Poke { off: 1042, val: *g.pick(&[0u8, 2, 0x80, 0xFF]) });
            ops.push(DcOp::Poke { off: 1043, val: *g.pick(&[0u8, 1, 0x80]) });
            ops.push(DcOp::Mount);
            ops.push(DcOp::Fsck);
            ops.push(DcOp::Repair);
            ops.push(DcOp::Fsck);
        }
        3 => {
            // Bad magic: the mount must fail closed.
            ops.push(DcOp::Poke { off: 1040, val: *g.pick(&[0u8, 0x34, 0xFF]) });
            ops.push(DcOp::Poke { off: 1041, val: *g.pick(&[0u8, 0x12, 0x9E]) });
            ops.push(DcOp::Mount);
            ops.push(DcOp::Fsck);
            ops.push(DcOp::Repair);
            ops.push(DcOp::Fsck);
            ops.push(DcOp::Mount);
        }
        4 => {
            // The A2-902 clock stamps new inodes.
            let (name, data) = dc_file(g);
            ops.push(DcOp::Now { t: *g.pick(&[0u32, 1, 0x1234_5678, 0x7F00_0001]) });
            ops.push(DcOp::Mount);
            ops.push(DcOp::MkFile { name, data });
            ops.push(DcOp::Stat { name });
            ops.push(DcOp::Sync);
            ops.push(DcOp::Stat { name });
            ops.push(DcOp::Drop);
        }
        5 => {
            // Sync idempotence and the clean/dirty cycle around it.
            let (name, data) = dc_file(g);
            ops.push(DcOp::Mount);
            ops.push(DcOp::Sync);
            ops.push(DcOp::Sync);
            ops.push(DcOp::MkFile { name, data });
            ops.push(DcOp::Sync);
            ops.push(DcOp::MkFile { name: (name % DC_NAMES) + 1, data: vec![1, 2, 3] });
            ops.push(DcOp::Sync);
            ops.push(DcOp::Drop);
            ops.push(DcOp::Mount);
            ops.push(DcOp::Cat { name });
        }
        6 => {
            // Reads before any write: the base image's files (none) and
            // the unmounted guard.
            ops.push(DcOp::Cat { name: 1 });
            ops.push(DcOp::Stat { name: 1 });
            ops.push(DcOp::Fsck);
            ops.push(DcOp::Mount);
            ops.push(DcOp::Cat { name: 1 });
            ops.push(DcOp::Cat { name: 2 });
            ops.push(DcOp::Drop);
        }
        _ => {
            // Random mix.
            for _ in 0..g.int(4usize..12) {
                match g.int(0u32..9) {
                    0 => ops.push(DcOp::Poke { off: g.int(1040u32..=1043), val: g.int(0u8..=255) }),
                    1 => ops.push(DcOp::Now { t: g.int(0u32..0x7F00_0000) }),
                    2 => ops.push(DcOp::Mount),
                    3 => {
                        let (name, data) = dc_file(g);
                        ops.push(DcOp::MkFile { name, data });
                    }
                    4 => ops.push(DcOp::Sync),
                    5 => ops.push(DcOp::Drop),
                    6 => ops.push(DcOp::Cat { name: g.int(1u8..=DC_NAMES) }),
                    7 => ops.push(DcOp::Stat { name: g.int(1u8..=DC_NAMES) }),
                    _ => ops.push(if g.int(0u32..2) == 0 { DcOp::Fsck } else { DcOp::Repair }),
                }
            }
        }
    }
    ops.truncate(DC_MAX_OPS);
    DcCase { ops }
}

fn shrink_dc(c: &DcCase, visitor: &mut dyn FnMut(DcCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: DcCase,
                     visitor: &mut dyn FnMut(DcCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.ops.len() {
        let mut ops = c.ops.clone();
        ops.remove(i);
        try_visit(DcCase { ops }, visitor)?;
    }
    for i in 0..c.ops.len() {
        let mut v = c.clone();
        v.ops[i] = match v.ops[i] {
            DcOp::Poke { off, .. } => DcOp::Poke { off, val: 0 },
            DcOp::Now { .. } => DcOp::Now { t: 0 },
            DcOp::Mount => DcOp::Mount,
            DcOp::MkFile { name, .. } => DcOp::MkFile { name, data: vec![] },
            DcOp::Sync => DcOp::Sync,
            DcOp::Drop => DcOp::Drop,
            DcOp::Cat { name } => DcOp::Cat { name },
            DcOp::Stat { name } => DcOp::Stat { name },
            DcOp::Fsck => DcOp::Drop,
            DcOp::Repair => DcOp::Repair,
        };
        try_visit(v, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_dc(c: &DcCase, g: &mut Source) -> DcCase {
    let mut m = c.clone();
    if !m.ops.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.ops.len());
        m.ops[i] = match m.ops[i] {
            DcOp::Poke { .. } => DcOp::Poke { off: g.int(1040u32..=1043), val: g.int(0u8..=255) },
            DcOp::Now { .. } => DcOp::Now { t: g.int(1u32..0x7F00_0000) },
            DcOp::Mount => DcOp::Mount,
            DcOp::MkFile { .. } => {
                let (name, data) = dc_file(g);
                DcOp::MkFile { name, data }
            }
            DcOp::Sync => DcOp::Sync,
            DcOp::Drop => DcOp::Drop,
            DcOp::Cat { .. } => DcOp::Cat { name: g.int(1u8..=DC_NAMES) },
            DcOp::Stat { .. } => DcOp::Stat { name: g.int(1u8..=DC_NAMES) },
            DcOp::Fsck => DcOp::Fsck,
            DcOp::Repair => DcOp::Repair,
        };
    } else if m.ops.len() < DC_MAX_OPS {
        m.ops.push(gen_dc(g).ops.pop().unwrap_or(DcOp::Sync));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the dirty_cycle slice, shrinker/mutator attached.
pub fn dc_gen() -> impl ephyra::Gen<Value = DcCase> {
    gen_dc.with_shrink(shrink_dc).with_mutate(mutate_dc).boxed()
}

// ---- a2boot_select slice (A2-1241) ----

/// Upper bound on tuples per case.
pub const AB_MAX_INPUTS: usize = 8;

/// One (banks, which, wozix128) selection input.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AbInput {
    pub banks: u8,
    pub which: u8,
    pub wozix: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AbCase {
    pub inputs: Vec<AbInput>,
}

impl AbCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= AB_MAX_INPUTS
            && self.inputs.iter().all(|i| i.which <= 2 && i.wozix <= 1)
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 4
    }
}

fn ab_input(g: &mut Source) -> AbInput {
    AbInput {
        banks: *g.pick(&[0u8, 1, 1, 1, 2, 3, 4, 4, 8, 8, 16, 64, 128, 255]),
        which: g.int(0u8..=2),
        wozix: g.int(0u8..=1),
    }
}

fn gen_ab(g: &mut Source) -> AbCase {
    let mut inputs: Vec<AbInput> = Vec::new();
    match g.int(0u32..6) {
        0 => {
            // The P6.10 decision table's corners.
            inputs.push(AbInput { banks: 1, which: 0, wozix: 1 });
            inputs.push(AbInput { banks: 1, which: 0, wozix: 0 });
            inputs.push(AbInput { banks: 1, which: 1, wozix: 1 });
            inputs.push(AbInput { banks: 1, which: 2, wozix: 1 });
        }
        1 => {
            // Machine sizes with and without the slim image.
            for banks in [1u8, 2, 4, 8, 16, 64] {
                if inputs.len() >= AB_MAX_INPUTS {
                    break;
                }
                inputs.push(AbInput { banks, which: 0, wozix: g.int(0u8..=1) });
            }
        }
        2 => {
            // Manual choices are never diverted.
            for which in [0u8, 1, 2] {
                inputs.push(AbInput { banks: *g.pick(&[1u8, 4, 8, 64]), which, wozix: 1 });
            }
        }
        3 => {
            // Degenerate bank counts (the wrap values stay pinned).
            for banks in [0u8, 2, 3] {
                inputs.push(AbInput { banks, which: *g.pick(&[0u8, 1, 2]), wozix: g.int(0u8..=1) });
            }
        }
        4 => {
            let n = g.int(2usize..=AB_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(ab_input(g));
            }
        }
        _ => {
            inputs.push(ab_input(g));
        }
    }
    inputs.truncate(AB_MAX_INPUTS);
    AbCase { inputs }
}

fn shrink_ab(c: &AbCase, visitor: &mut dyn FnMut(AbCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: AbCase,
                     visitor: &mut dyn FnMut(AbCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(AbCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        let mut v = c.clone();
        v.inputs[i] = match v.inputs[i] {
            AbInput { banks, which, wozix } => AbInput { banks, which, wozix: wozix.min(1) },
        };
        try_visit(v, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_ab(c: &AbCase, g: &mut Source) -> AbCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = match m.inputs[i] {
            AbInput { .. } => AbInput {
                banks: *g.pick(&[0u8, 1, 4, 8, 64]),
                which: g.int(0u8..=2),
                wozix: g.int(0u8..=1),
            },
        };
    } else if m.inputs.len() < AB_MAX_INPUTS {
        m.inputs.push(ab_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2boot_select slice, shrinker/mutator attached.
pub fn ab_gen() -> impl ephyra::Gen<Value = AbCase> {
    gen_ab.with_shrink(shrink_ab).with_mutate(mutate_ab).boxed()
}

// ---- svc_inetd_auto slice (A2-1259) ----

/// Upper bound on cases per `SiaCase`.
pub const SIA_MAX_INPUTS: usize = 8;
/// Pool sizes (the texts live in `svc_inetd_auto`; the generator draws
/// indices, so a case stays small and shrinkable).
pub const SIA_CONF_POOL: usize = 12;
pub const SIA_CMDLINE_POOL: usize = 10;
pub const SIA_ICONF_POOL: usize = 18;

/// One boot case: machine size, chip presence, and the pool indices of
/// the `/etc/rc.conf`, `/boot/cmdline` and `/etc/inetd.conf` inputs.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SiaInput {
    pub banks: u8,
    pub chip: u8,
    pub conf: u8,
    pub cmdline: u8,
    pub iconf: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SiaCase {
    pub inputs: Vec<SiaInput>,
}

impl SiaCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= SIA_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                i.chip <= 1
                    && (i.conf as usize) < SIA_CONF_POOL
                    && (i.cmdline as usize) < SIA_CMDLINE_POOL
                    && (i.iconf as usize) < SIA_ICONF_POOL
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn sia_input(g: &mut Source) -> SiaInput {
    SiaInput {
        banks: *g.pick(&[0u8, 1, 2, 4, 4, 7, 7, 8, 8, 8, 16, 64, 128, 255]),
        chip: g.int(0u8..=1),
        conf: g.int(0u8..SIA_CONF_POOL as u8),
        cmdline: g.int(0u8..SIA_CMDLINE_POOL as u8),
        iconf: g.int(0u8..SIA_ICONF_POOL as u8),
    }
}

fn gen_sia(g: &mut Source) -> SiaCase {
    let mut inputs: Vec<SiaInput> = Vec::new();
    match g.int(0u32..7) {
        0 => {
            // The AUTO corner: one 8-bank chipped machine under every
            // explicit decision and /boot/cmdline opt-out.
            for (conf, cmdline) in [(3u8, 0u8), (4, 0), (4, 5), (4, 6), (4, 7), (5, 0), (6, 0), (7, 0)] {
                inputs.push(SiaInput { banks: 8, chip: 1, conf, cmdline, iconf: 0 });
            }
        }
        1 => {
            // The bank floor around SIA_AUTO_BANKS, with and without a chip.
            for banks in [6u8, 7, 8, 9, 16] {
                inputs.push(SiaInput { banks, chip: 1, conf: 4, cmdline: 0, iconf: 0 });
            }
            for banks in [7u8, 8] {
                inputs.push(SiaInput { banks, chip: 0, conf: 4, cmdline: 0, iconf: 0 });
            }
        }
        2 => {
            // inetd.conf: valid, high-bit, CR/CRLF and every reject path.
            for iconf in [0u8, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17] {
                if inputs.len() >= SIA_MAX_INPUTS {
                    break;
                }
                inputs.push(SiaInput { banks: 8, chip: 1, conf: 4, cmdline: 0, iconf });
            }
        }
        3 => {
            // The boot runlevel axis, with and without an explicit decision.
            for (conf, cmdline) in [(1u8, 0u8), (1, 3), (2, 0), (2, 5), (3, 0), (3, 4), (4, 1), (4, 8), (4, 9), (10, 0), (11, 0)] {
                if inputs.len() >= SIA_MAX_INPUTS {
                    break;
                }
                inputs.push(SiaInput { banks: 8, chip: 1, conf, cmdline, iconf: 1 });
            }
        }
        4 => {
            // A pool sweep at one machine.
            for conf in 0..SIA_CONF_POOL as u8 {
                inputs.push(SiaInput { banks: 8, chip: 1, conf, cmdline: (conf as usize % SIA_CMDLINE_POOL) as u8, iconf: 0 });
            }
        }
        5 => {
            let n = g.int(2usize..=SIA_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(sia_input(g));
            }
        }
        _ => {
            inputs.push(sia_input(g));
        }
    }
    inputs.truncate(SIA_MAX_INPUTS);
    SiaCase { inputs }
}

fn shrink_sia(c: &SiaCase, visitor: &mut dyn FnMut(SiaCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: SiaCase,
                     visitor: &mut dyn FnMut(SiaCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(SiaCase { inputs }, visitor)?;
    }
    // Pull pool indices toward the first entry so a parse failure can
    // shrink to the smallest config that still shows it.
    for i in 0..c.inputs.len() {
        for field in 0..3usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            v.inputs[i] = match field {
                0 if old.conf != 0 => SiaInput { conf: 0, ..old.clone() },
                1 if old.cmdline != 0 => SiaInput { cmdline: 0, ..old.clone() },
                2 if old.iconf != 0 => SiaInput { iconf: 0, ..old.clone() },
                _ => continue,
            };
            try_visit(v, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_sia(c: &SiaCase, g: &mut Source) -> SiaCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = sia_input(g);
    } else if m.inputs.len() < SIA_MAX_INPUTS {
        m.inputs.push(sia_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the svc_inetd_auto slice, shrinker/mutator attached.
pub fn sia_gen() -> impl ephyra::Gen<Value = SiaCase> {
    gen_sia.with_shrink(shrink_sia).with_mutate(mutate_sia).boxed()
}

// ---- cb_pool_geom slice (A2-1265) ----

/// Upper bound on cases per `CbCase`.
pub const CB_MAX_INPUTS: usize = 8;
/// The argv pool (texts live in `cb_pool_geom::arg_pool` via this table;
/// the generator draws indices, so a case stays small and shrinkable).
/// Index 0 is the bare invocation; the last entry is `cbank child`.
pub const CB_ARG_POOL: [&str; 19] = [
    "", "0", "1", "14", "15", "16", "47", "48", "49", "64", "80", "255", "256", "270", "-1",
    "abc", "14x", " 14", "child",
];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CbInput {
    pub banks: u8,
    pub arg: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CbCase {
    pub inputs: Vec<CbInput>,
}

impl CbCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= CB_MAX_INPUTS
            && self.inputs.iter().all(|i| (i.arg as usize) < CB_ARG_POOL.len())
    }
    pub fn size(&self) -> u64 {
        self.inputs
            .iter()
            .map(|i| 1 + u64::from(i.banks != 0) + u64::from(i.arg != 0))
            .sum()
    }
}

fn cb_input(g: &mut Source) -> CbInput {
    CbInput {
        banks: *g.pick(&[0u8, 1, 7, 8, 8, 16, 32, 46, 47, 48, 48, 49, 50, 62, 62, 64, 64, 65, 127, 128, 255]),
        arg: g.int(0u8..CB_ARG_POOL.len() as u8),
    }
}

fn gen_cb(g: &mut Source) -> CbCase {
    let inp = |banks: u8, arg: u8| CbInput { banks, arg };
    let inputs: Vec<CbInput> = match g.int(0u32..7) {
        0 => {
            // Geometry edge sweep, bare: the reserve boundary, the
            // 62/64/128-bank live configurations, and the extremes.
            [0u8, 48, 49, 62, 64, 128, 255, 8].iter().map(|&b| inp(b, 0)).collect()
        }
        1 => {
            // Bare adapt across the zero/live boundary and both models.
            [0u8, 8, 48, 49, 50, 62, 64, 128].iter().map(|&b| inp(b, 0)).collect()
        }
        2 => {
            // Explicit exact and off-by-one misses (arg indices:
            // 3="14", 4="15", 12="256" wraps to 0, 13="270" wraps to 14).
            vec![
                inp(62, 3), inp(64, 5), inp(64, 4), inp(48, 1),
                inp(49, 2), inp(8, 1), inp(128, 10), inp(62, 1),
            ]
        }
        3 => {
            // atoi/u8-wrap edges on a zero pool (8 banks) and the live
            // 62-bank pool: 11="255", 12="256", 13="270", 14="-1",
            // 15="abc", 16="14x", 17=" 14".
            vec![
                inp(8, 12), inp(8, 13), inp(8, 14), inp(8, 15),
                inp(8, 16), inp(8, 17), inp(62, 13), inp(62, 17),
            ]
        }
        4 => {
            // The child helper at, below and above its 2-bank alloc.
            [0u8, 1, 2, 49, 50, 62, 64, 128]
                .iter()
                .map(|&b| inp(b, 18))
                .collect()
        }
        5 => {
            let n = g.int(2usize..=CB_MAX_INPUTS);
            (0..n).map(|_| cb_input(g)).collect()
        }
        _ => vec![cb_input(g)],
    };
    CbCase { inputs }
}

fn shrink_cb(c: &CbCase, visitor: &mut dyn FnMut(CbCase) -> ControlFlow<()>) -> ControlFlow<()> {
    // One-step candidates only, hard-capped at 16 emitted (A2-1089):
    // drop one input, or pull one field of the remaining inputs to 0.
    let mut emitted = 0usize;
    let mut try_visit = |cand: CbCase,
                         visitor: &mut dyn FnMut(CbCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if emitted < 16 && cand.size() < c.size() && cand.in_support() {
            emitted += 1;
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(CbCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        if c.inputs[i].banks != 0 {
            let mut v = c.clone();
            v.inputs[i].banks = 0;
            try_visit(v, visitor)?;
        }
        if c.inputs[i].arg != 0 {
            let mut v = c.clone();
            v.inputs[i].arg = 0;
            try_visit(v, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_cb(c: &CbCase, g: &mut Source) -> CbCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = cb_input(g);
    } else if m.inputs.len() < CB_MAX_INPUTS {
        m.inputs.push(cb_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cb_pool_geom slice, shrinker/mutator attached.
pub fn cb_gen() -> impl ephyra::Gen<Value = CbCase> {
    gen_cb.with_shrink(shrink_cb).with_mutate(mutate_cb).boxed()
}

// ---- getty_service_irq slice (A2-1261) ----

/// Upper bound on cases per `GiaCase`.
pub const GIA_MAX_INPUTS: usize = 8;
/// Pool sizes (the texts live in `getty_service_irq`).
pub const GIA_CONF_POOL: usize = 12;
pub const GIA_CMDLINE_POOL: usize = 8;
pub const GIA_CMD_POOL: usize = 16;

/// One A2-1247/A2-1252 case. `kind` selects the sub-contract and the four
/// payload bytes carry that contract's inputs:
///   0 boot:   a = rc.conf index, b = probed banks, c = bit0 SSC present,
///             d = cmdline index
///   1 holder: a..d = four packed process rows (`state_kind << 6 | cmd_index`)
///   2 irq:    a = command register, b = control register, c = getty line
///             byte, d = stty request byte
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct GiaInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct GiaCase {
    pub inputs: Vec<GiaInput>,
}

impl GiaCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= GIA_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => {
                    (i.a as usize) < GIA_CONF_POOL && (i.d as usize) < GIA_CMDLINE_POOL && i.c <= 1
                }
                1 => [i.a, i.b, i.c, i.d]
                    .iter()
                    .all(|r| ((r & 0x3F) as usize) < GIA_CMD_POOL),
                2 => true,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn gia_boot_input(g: &mut Source) -> GiaInput {
    GiaInput {
        kind: 0,
        a: g.int(0u8..GIA_CONF_POOL as u8),
        b: *g.pick(&[0u8, 4, 7, 7, 8, 8, 8, 16, 64, 255]),
        c: g.int(0u8..=1),
        d: g.int(0u8..GIA_CMDLINE_POOL as u8),
    }
}

fn gia_row(g: &mut Source) -> u8 {
    let (kind, idx) = *g.pick(&[
        (2u8, 0u8),
        (2, 1),
        (2, 2),
        (2, 3),
        (2, 4),
        (2, 5),
        (2, 6),
        (2, 7),
        (2, 8),
        (2, 9),
        (2, 10),
        (2, 11),
        (2, 12),
        (2, 13),
        (2, 14),
        (2, 15),
        (1, 0),
        (1, 4),
        (3, 0),
        (3, 4),
        (0, 0),
    ]);
    (kind << 6) | idx
}

fn gia_holder_input(g: &mut Source) -> GiaInput {
    GiaInput {
        kind: 1,
        a: gia_row(g),
        b: gia_row(g),
        c: gia_row(g),
        d: gia_row(g),
    }
}

fn gia_irq_input(g: &mut Source) -> GiaInput {
    GiaInput {
        kind: 2,
        a: *g.pick(&[0u8, 0, 1, 3, 9, 0x0B, 0x0D, 0x11, 0x1F, 0x0A, 0xFF]),
        b: *g.pick(&[0u8, 0, 0x10, 0x1E, 0x9E, 0x2E, 0xFF]),
        c: *g.pick(&[0u8, 0, 0x20, 0x24, 0x40, 0x54, 0x80, 0xC0, 0xFF]),
        d: *g.pick(&[0u8, 0, 0x02, 0x10, 0x40, 0x80, 0xF0, 0xFF]),
    }
}

fn gia_input(g: &mut Source) -> GiaInput {
    match g.int(0u32..3) {
        0 => gia_boot_input(g),
        1 => gia_holder_input(g),
        _ => gia_irq_input(g),
    }
}

fn gen_gia(g: &mut Source) -> GiaCase {
    let mut inputs: Vec<GiaInput> = Vec::new();
    match g.int(0u32..7) {
        0 => {
            // The getty gate corners: AUTO/YES/NO over the bank floor, the
            // SSC presence and the netd resolution.
            for (a, b, c, d) in [
                (0u8, 8u8, 1u8, 0u8),
                (0, 7, 1, 0),
                (0, 8, 0, 0),
                (3, 8, 1, 1),
                (4, 4, 1, 0),
                (5, 8, 1, 0),
                (10, 8, 1, 2),
            ] {
                inputs.push(GiaInput { kind: 0, a, b, c, d });
            }
        }
        1 => {
            // The netd-resolution axis: the gate reads the default runlevel
            // while the spawn decision reads the boot cmdline level.
            for (a, d) in [(1u8, 0u8), (1, 1), (10, 2), (10, 1), (0, 2), (0, 5), (11, 0), (8, 0)] {
                inputs.push(GiaInput { kind: 0, a, b: 8, c: 1, d });
            }
        }
        2 => {
            // The argv axis.
            for a in [6u8, 7, 8, 4, 0, 3, 9, 11] {
                inputs.push(GiaInput { kind: 0, a, b: 8, c: 1, d: 0 });
            }
        }
        3 => {
            // Holder row tables: a holder first, later, absent, unused.
            inputs.push(GiaInput { kind: 1, a: (2 << 6) | 0, b: (2 << 6) | 1, c: (2 << 6) | 2, d: 0 });
            inputs.push(GiaInput { kind: 1, a: (2 << 6) | 4, b: (2 << 6) | 5, c: (2 << 6) | 13, d: (1 << 6) | 0 });
            inputs.push(GiaInput { kind: 1, a: (2 << 6) | 14, b: (2 << 6) | 15, c: (2 << 6) | 7, d: (3 << 6) | 0 });
            inputs.push(GiaInput { kind: 1, a: (1 << 6) | 4, b: (0 << 6) | 0, c: (3 << 6) | 4, d: (2 << 6) | 2 });
            inputs.push(GiaInput { kind: 1, a: (2 << 6) | 6, b: (2 << 6) | 10, c: (2 << 6) | 12, d: (2 << 6) | 11 });
            inputs.push(GiaInput { kind: 1, a: (2 << 6) | 8, b: (2 << 6) | 9, c: (2 << 6) | 3, d: (3 << 6) | 0 });
        }
        4 => {
            // IRQ corners: polled, DTR, IRD-set, stop bits, never-programmed.
            for (a, b, c, d) in [
                (0u8, 0u8, 0u8, 0u8),
                (0x0B, 0x1E, 0, 0),
                (0x09, 0x00, 0x15, 0),
                (0x01, 0x9E, 0x44, 0xF0),
                (0x03, 0x9E, 0xC0, 0xFF),
                (0xFF, 0xFF, 0xFF, 0xFF),
            ] {
                inputs.push(GiaInput { kind: 2, a, b, c, d });
            }
        }
        5 => {
            let n = g.int(2usize..=GIA_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(gia_input(g));
            }
        }
        _ => {
            inputs.push(gia_input(g));
        }
    }
    inputs.truncate(GIA_MAX_INPUTS);
    GiaCase { inputs }
}

fn shrink_gia(c: &GiaCase, visitor: &mut dyn FnMut(GiaCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: GiaCase,
                     visitor: &mut dyn FnMut(GiaCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(GiaCase { inputs }, visitor)?;
    }
    // Pull pool indices toward the first entry so a failure can shrink to
    // the smallest input that still shows it.
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pull = |old: &GiaInput, field: usize| -> Option<GiaInput> {
                let mut n = old.clone();
                match field {
                    0 if old.a != 0 => n.a = 0,
                    1 if old.b != 0 => n.b = 0,
                    2 if old.c != 0 => n.c = 0,
                    3 if old.d != 0 => n.d = 0,
                    _ => return None,
                }
                Some(n)
            };
            match pull(&old, field) {
                Some(n) => v.inputs[i] = n,
                None => continue,
            }
            try_visit(v, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_gia(c: &GiaCase, g: &mut Source) -> GiaCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = gia_input(g);
    } else if m.inputs.len() < GIA_MAX_INPUTS {
        m.inputs.push(gia_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the getty_service_irq slice, shrinker/mutator attached.
pub fn gia_gen() -> impl ephyra::Gen<Value = GiaCase> {
    gen_gia.with_shrink(shrink_gia).with_mutate(mutate_gia).boxed()
}

// ---- a2xterm_cr_font slice (A2-1267) ----

/// Upper bound on cases per `AxfCase`.
pub const AXF_MAX_INPUTS: usize = 8;
/// Feed-script pool size (the scripts live in `a2xterm_cr_font`).
pub const AXF_SCRIPT_POOL: usize = 24;
/// Font-name pool size.
pub const AXF_FONT_POOL: usize = 10;
/// QueryFont reply pool size.
pub const AXF_REPLY_POOL: usize = 14;

/// One `a2xterm` probe. `kind` 0 is a feed script (index into the
/// script pool); `kind` 1 is a `-f <font>` query (name + reply index,
/// with `flags` bit 0 `-q` and bit 1 `-f`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AxfInput {
    pub kind: u8,
    pub script: u8,
    pub font: u8,
    pub reply: u8,
    pub flags: u8,
}

impl AxfInput {
    pub fn in_support(&self) -> bool {
        match self.kind {
            0 => (self.script as usize) < AXF_SCRIPT_POOL,
            1 => (self.font as usize) < AXF_FONT_POOL && (self.reply as usize) < AXF_REPLY_POOL,
            _ => false,
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AxfCase {
    pub inputs: Vec<AxfInput>,
}

impl AxfCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= AXF_MAX_INPUTS
            && self.inputs.iter().all(|i| i.in_support())
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn axf_input(g: &mut Source) -> AxfInput {
    AxfInput {
        kind: g.int(0u8..=1),
        script: g.int(0u8..AXF_SCRIPT_POOL as u8),
        font: g.int(0u8..AXF_FONT_POOL as u8),
        reply: g.int(0u8..AXF_REPLY_POOL as u8),
        flags: g.int(0u8..=3),
    }
}

fn gen_axf(g: &mut Source) -> AxfCase {
    let mut inputs: Vec<AxfInput> = Vec::new();
    match g.int(0u32..6) {
        0 => {
            // The CR/LF/CRLF corner: every script, one at a time.
            for script in 0..AXF_SCRIPT_POOL as u8 {
                inputs.push(AxfInput { kind: 0, script, font: 0, reply: 0, flags: 0 });
            }
        }
        1 => {
            // The font corner: every name and reply pair that matters.
            for (font, reply) in [(0u8, 0u8), (0, 4), (0, 5), (0, 6), (0, 8), (0, 9), (0, 10), (0, 11), (0, 13)] {
                inputs.push(AxfInput { kind: 1, script: 0, font, reply, flags: 2 });
            }
        }
        2 => {
            // The name-length axis: empty, 1, 64, 65, 100.
            for font in [3u8, 1, 2, 4, 9] {
                inputs.push(AxfInput { kind: 1, script: 0, font, reply: 0, flags: 2 });
            }
        }
        3 => {
            // The reply-validity sweep at one name.
            for reply in 0..AXF_REPLY_POOL as u8 {
                if inputs.len() >= AXF_MAX_INPUTS {
                    break;
                }
                inputs.push(AxfInput { kind: 1, script: 0, font: 0, reply, flags: 2 });
            }
        }
        4 => {
            // The flag axis: no -q, -q, -f, both.
            for flags in 0u8..=3 {
                inputs.push(AxfInput { kind: 1, script: 0, font: 0, reply: 0, flags });
            }
        }
        _ => {
            let n = g.int(2usize..=AXF_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(axf_input(g));
            }
        }
    }
    inputs.truncate(AXF_MAX_INPUTS);
    AxfCase { inputs }
}

fn shrink_axf(c: &AxfCase, visitor: &mut dyn FnMut(AxfCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: AxfCase,
                     visitor: &mut dyn FnMut(AxfCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(AxfCase { inputs }, visitor)?;
    }
    // Pull indices toward 0 so a failure can shrink to the smallest
    // script/reply that still shows it.
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i];
            v.inputs[i] = match field {
                0 if old.script != 0 => AxfInput { script: 0, ..old },
                1 if old.font != 0 => AxfInput { font: 0, ..old },
                2 if old.reply != 0 => AxfInput { reply: 0, ..old },
                3 if old.flags != 0 => AxfInput { flags: 0, ..old },
                _ => continue,
            };
            try_visit(v, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_axf(c: &AxfCase, g: &mut Source) -> AxfCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = axf_input(g);
    } else if m.inputs.len() < AXF_MAX_INPUTS {
        m.inputs.push(axf_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2xterm_cr_font slice, shrinker/mutator attached.
pub fn axf_gen() -> impl ephyra::Gen<Value = AxfCase> {
    gen_axf.with_shrink(shrink_axf).with_mutate(mutate_axf).boxed()
}

// ---- lsslot_via_probe slice (A2-1268) ----

/// Upper bound on inputs per `LvpCase`.
pub const LVP_MAX_INPUTS: usize = 8;

/// One A2-1250 lsslot case. `kind` selects the sub-contract and the four
/// payload bytes carry that contract's inputs:
///   0 via:  a = bus model (0 full 6522, 1 echo without IER bit 7, 2 stuck
///           at $A5, 3 floating zeros), b = the initial T1L-L latch,
///           c = the IER enable bits, d = the T1C-L counter
///   1 gate: a = slot type (`LSS_NONE`..`LSS_PASCAL`), b = W5100 claimed,
///           c = internal 80-column ROM mapped, d = spare
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct LvpInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct LvpCase {
    pub inputs: Vec<LvpInput>,
}

impl LvpCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= LVP_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.a <= 3,
                1 => i.a <= 8 && i.b <= 1 && i.c <= 1,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn lvp_via_input(g: &mut Source) -> LvpInput {
    LvpInput {
        kind: 0,
        a: g.int(0u8..4),
        b: *g.pick(&[0u8, 0x33, 0xA5, 0x5A, 0xFF, 0x01]),
        c: *g.pick(&[0u8, 0, 0x40, 0x7F, 0x80, 0xFF]),
        d: g.int(0u8..=255),
    }
}

fn lvp_gate_input(g: &mut Source) -> LvpInput {
    LvpInput {
        kind: 1,
        a: g.int(0u8..=8),
        b: g.int(0u8..=1),
        c: g.int(0u8..=1),
        d: g.int(0u8..=1),
    }
}

fn lvp_input(g: &mut Source) -> LvpInput {
    if g.int(0u32..2) == 0 {
        lvp_via_input(g)
    } else {
        lvp_gate_input(g)
    }
}

fn gen_lvp(g: &mut Source) -> LvpCase {
    let mut inputs: Vec<LvpInput> = Vec::new();
    match g.int(0u32..7) {
        0 => {
            // The four bus models over the latch/echo corners: the full VIA
            // starts every echo path, the rest must reject.
            for (a, b, c, d) in [
                (0u8, 0x33u8, 0x00u8, 0x10u8),
                (0, 0xA5, 0xFF, 0x00),
                (0, 0x5A, 0x00, 0x40),
                (1, 0x33, 0x00, 0x10),
                (1, 0x33, 0xFF, 0x10),
                (2, 0x00, 0x00, 0x00),
                (3, 0x33, 0xFF, 0x55),
            ] {
                inputs.push(LvpInput { kind: 0, a, b, c, d });
            }
        }
        1 => {
            // The latch axis: what the card held before the probe.
            for b in [0x00u8, 0x01, 0x5A, 0xA5, 0xFF, 0x33, 0x80] {
                inputs.push(LvpInput { kind: 0, a: 0, b, c: 0, d: 0x10 });
            }
        }
        2 => {
            // The IER axis on the two echo-passes.
            for (a, c) in [(0u8, 0u8), (0, 0x7F), (0, 0x80), (0, 0xFF), (1, 0x00), (1, 0xFF)] {
                inputs.push(LvpInput { kind: 0, a, b: 0x33, c, d: 0x10 });
            }
        }
        3 => {
            // The gate truth table corners.
            for (a, b, c) in [
                (0u8, 0u8, 0u8),
                (0, 1, 0),
                (0, 0, 1),
                (0, 1, 1),
                (4, 0, 0),
                (1, 0, 0),
                (2, 1, 1),
                (8, 0, 0),
            ] {
                inputs.push(LvpInput { kind: 1, a, b, c, d: 0 });
            }
        }
        4 => {
            // T1C-L counters: the model ticks on a read, so a mutation that
            // reads it also changes t1 state.
            for d in [0x00u8, 0x01, 0x80, 0xFF] {
                inputs.push(LvpInput { kind: 0, a: 0, b: 0x33, c: 0, d });
            }
        }
        5 => {
            let n = g.int(2usize..=LVP_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(lvp_input(g));
            }
        }
        _ => {
            inputs.push(lvp_input(g));
        }
    }
    inputs.truncate(LVP_MAX_INPUTS);
    LvpCase { inputs }
}

fn shrink_lvp(c: &LvpCase, visitor: &mut dyn FnMut(LvpCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: LvpCase,
                     visitor: &mut dyn FnMut(LvpCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(LvpCase { inputs }, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_lvp(c: &LvpCase, g: &mut Source) -> LvpCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = lvp_input(g);
    } else if m.inputs.len() < LVP_MAX_INPUTS {
        m.inputs.push(lvp_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the lsslot_via_probe slice, shrinker/mutator attached.
pub fn lvp_gen() -> impl ephyra::Gen<Value = LvpCase> {
    gen_lvp.with_shrink(shrink_lvp).with_mutate(mutate_lvp).boxed()
}

// ---- ping_telnet_guard slice (A2-1269) ----

/// Upper bound on cases per `PtgCase` (the mutation witness needs 9).
pub const PTG_MAX_INPUTS: usize = 10;
/// Pool sizes (the texts live in `ping_telnet_guard`).
pub const PTG_PING_ARGV_POOL: usize = 15;
pub const PTG_TELNET_ARGV_POOL: usize = 16;
pub const PTG_HOST_POOL: usize = 14;
pub const PTG_PORT_POOL: usize = 7; // 0 = no -p, else pool index + 1

/// One A2-1249/A2-1253 case. `kind` selects the sub-contract:
///   0 ping mode:  a = flags (1 -I, 2 -T, 4 port, 8 ip, 16 netd, 32 chip,
///                 64 -S), b = backend (0 unset, 1 netd, 2 other), c = held
///   1 ping argv:  a = ping argv pool index
///   2 telnet:     a = telnet argv pool index, b = backend
///   3 ping target: a = host pool index, b = port index (0 = none),
///                 c = bit0 force-TCP
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PtgInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PtgCase {
    pub inputs: Vec<PtgInput>,
}

impl PtgCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= PTG_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.b <= 2 && i.c <= 1 && i.d == 0,
                1 => (i.a as usize) < PTG_PING_ARGV_POOL && i.b == 0 && i.c == 0 && i.d == 0,
                2 => (i.a as usize) < PTG_TELNET_ARGV_POOL && i.b <= 2 && i.c == 0 && i.d == 0,
                3 => {
                    (i.a as usize) < PTG_HOST_POOL
                        && (i.b as usize) < PTG_PORT_POOL
                        && i.c <= 1
                        && i.d == 0
                }
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn ptg_ping_flags(g: &mut Source) -> u8 {
    *g.pick(&[
        0u8, 8, 40, 32, 24, 16, 4, 12, 44, 2, 10, 42, 64, 104, 72, 96, 1, 9, 3, 65, 127,
    ])
}

fn ptg_input(g: &mut Source) -> PtgInput {
    match g.int(0u32..4) {
        0 => PtgInput {
            kind: 0,
            a: ptg_ping_flags(g),
            b: g.int(0u8..=2),
            c: g.int(0u8..=1),
            d: 0,
        },
        1 => PtgInput {
            kind: 1,
            a: g.int(0u8..PTG_PING_ARGV_POOL as u8),
            b: 0,
            c: 0,
            d: 0,
        },
        2 => PtgInput {
            kind: 2,
            a: g.int(0u8..PTG_TELNET_ARGV_POOL as u8),
            b: g.int(0u8..=2),
            c: 0,
            d: 0,
        },
        _ => PtgInput {
            kind: 3,
            a: g.int(0u8..PTG_HOST_POOL as u8),
            b: g.int(0u8..PTG_PORT_POOL as u8),
            c: g.int(0u8..=1),
            d: 0,
        },
    }
}

fn gen_ptg(g: &mut Source) -> PtgCase {
    let mut inputs: Vec<PtgInput> = Vec::new();
    match g.int(0u32..7) {
        0 => {
            // Chip-first corners: bare IPv4 + chip + no netd refuses; the
            // gateway blocks on chip/held; -S and backend=netd override.
            for (a, b, c) in [
                (40u8, 0u8, 0u8),
                (32, 0, 0),
                (32, 0, 1),
                (96, 0, 1),
                (104, 0, 0),
                (24, 0, 0),
                (8, 1, 0),
                (44, 0, 0),
            ] {
                inputs.push(PtgInput { kind: 0, a, b, c, d: 0 });
            }
        }
        1 => {
            // Ping argv corners: -h/--help are unknown options (exit 2).
            for a in [2u8, 3, 0, 12, 10, 11, 5, 8] {
                inputs.push(PtgInput { kind: 1, a, b: 0, c: 0, d: 0 });
            }
        }
        2 => {
            // Telnet corners over both backends that matter.
            for (a, b) in [(0u8, 0u8), (1, 0), (2, 0), (2, 1), (3, 1), (5, 0), (8, 2), (12, 0)] {
                inputs.push(PtgInput { kind: 2, a, b, c: 0, d: 0 });
            }
        }
        3 => {
            // Target corners: -T :80, explicit ports, bad hosts.
            for (a, b, c) in [(0u8, 0u8, 1u8), (0, 1, 0), (2, 0, 0), (6, 0, 0), (9, 0, 0), (3, 0, 0), (1, 3, 0), (4, 0, 1)] {
                inputs.push(PtgInput { kind: 3, a, b, c, d: 0 });
            }
        }
        4 => {
            // The mutation witness bundle (one tripwire per mutation).
            for (kind, a, b, c) in [
                (0u8, 40u8, 0u8, 0u8),
                (0, 32, 0, 0),
                (0, 104, 0, 0),
                (2, 2, 0, 0),
                (2, 2, 1, 0),
                (2, 1, 0, 0),
                (3, 0, 0, 1),
                (3, 6, 0, 0),
            ] {
                inputs.push(PtgInput { kind, a, b, c, d: 0 });
            }
        }
        5 => {
            let n = g.int(2usize..=PTG_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(ptg_input(g));
            }
        }
        _ => {
            inputs.push(ptg_input(g));
        }
    }
    inputs.truncate(PTG_MAX_INPUTS);
    PtgCase { inputs }
}

fn shrink_ptg(c: &PtgCase, visitor: &mut dyn FnMut(PtgCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: PtgCase,
                     visitor: &mut dyn FnMut(PtgCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(PtgCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if !(old.kind == 1 && old.a == 0) && !(old.kind == 2 && old.a == 0) && !(old.kind == 3 && old.a == 0) && old.a != 0 => {
                    v.inputs[i].a = 0;
                    true
                }
                1 if old.b != 0 => {
                    v.inputs[i].b = 0;
                    true
                }
                2 if old.c != 0 => {
                    v.inputs[i].c = 0;
                    true
                }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_ptg(c: &PtgCase, g: &mut Source) -> PtgCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = ptg_input(g);
    } else if m.inputs.len() < PTG_MAX_INPUTS {
        m.inputs.push(ptg_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the ping_telnet_guard slice, shrinker/mutator attached.
pub fn ptg_gen() -> impl ephyra::Gen<Value = PtgCase> {
    gen_ptg.with_shrink(shrink_ptg).with_mutate(mutate_ptg).boxed()
}

// ---- ed_dirty_write slice (A2-1270) ----

/// Upper bound on cases per `EdwCase` (the mutation witness needs 9
/// scenarios, each a real host `ed` invocation).
pub const EDW_MAX_INPUTS: usize = 10;

/// One A2-1251 `/bin/ed` dirty-flag scenario. `a` = initial lines
/// (0 = no current file; 1..=4 = existing f.txt). `kind` selects:
///   0 full write: b target (0 new explicit, 1 current explicit,
///       2 current default), c range form (0 default, 1 `1,$`),
///       d bit0 post-write mutate
///   1 partial write: b range (0 `1,1w`, 1 `1,n-1w`, 2 `2,$w`)
///   2 mutate-then-q: b (0 append, 1 delete-one, 2 sub-hit,
///       3 sub-miss, 4 delete-all)
///   3 failed write: b range form (0 default, 1 `1,$`)
///   4 empty-buffer full write: b/c as kind 0 (init forced to 3)
///   5 quit variants: b (0 q,q, 1 Q, 2 q+EOF, 3 re-warn, 4 clean q)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct EdwInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct EdwCase {
    pub inputs: Vec<EdwInput>,
}

impl EdwCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= EDW_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                i.a <= 4
                    && match i.kind {
                        0 => i.b <= 2 && i.c <= 1 && i.d <= 1,
                        1 => i.b <= 2 && i.c == 0 && i.d == 0,
                        2 => i.b <= 4 && i.c == 0 && i.d == 0,
                        3 => i.b <= 1 && i.c == 0 && i.d == 0,
                        4 => i.b <= 2 && i.c <= 1 && i.d == 0,
                        5 => i.b <= 4 && i.c == 0 && i.d == 0,
                        _ => false,
                    }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn edw_input(g: &mut Source) -> EdwInput {
    let kind = g.int(0u8..=5);
    let (b_hi, c_hi, d_hi) = match kind {
        0 => (2u8, 1u8, 1u8),
        1 => (2, 0, 0),
        2 => (4, 0, 0),
        3 => (1, 0, 0),
        4 => (2, 1, 0),
        _ => (4, 0, 0),
    };
    EdwInput {
        kind,
        a: g.int(0u8..=4),
        b: g.int(0u8..=b_hi),
        c: if c_hi == 0 { 0 } else { g.int(0u8..=c_hi) },
        d: if d_hi == 0 { 0 } else { g.int(0u8..=d_hi) },
    }
}

fn gen_edw(g: &mut Source) -> EdwCase {
    let mut inputs: Vec<EdwInput> = Vec::new();
    match g.int(0u32..7) {
        0 => {
            // The exact physical repro + full-write target/range corners.
            for (kind, a, b, c, d) in [
                (0u8, 0u8, 0u8, 0u8, 0u8),
                (0, 3, 0, 0, 0),
                (0, 3, 1, 0, 0),
                (0, 3, 2, 0, 0),
                (0, 3, 0, 1, 0),
                (0, 3, 2, 1, 0),
                (0, 3, 0, 0, 1),
                (5, 3, 0, 0, 0),
            ] {
                inputs.push(EdwInput { kind, a, b, c, d });
            }
        }
        1 => {
            for (kind, a, b, c, d) in [
                (1u8, 2u8, 0u8, 0u8, 0u8),
                (1, 3, 1, 0, 0),
                (1, 3, 2, 0, 0),
                (3, 1, 0, 0, 0),
                (3, 0, 1, 0, 0),
                (4, 0, 2, 1, 0),
                (0, 1, 1, 1, 1),
                (2, 2, 3, 0, 0),
            ] {
                inputs.push(EdwInput { kind, a, b, c, d });
            }
        }
        2 => {
            for (kind, a, b, c, d) in [
                (2u8, 1u8, 0u8, 0u8, 0u8),
                (2, 2, 1, 0, 0),
                (2, 3, 2, 0, 0),
                (2, 2, 4, 0, 0),
                (5, 2, 0, 0, 0),
                (5, 2, 1, 0, 0),
                (5, 2, 2, 0, 0),
                (5, 2, 3, 0, 0),
                (5, 2, 4, 0, 0),
            ] {
                inputs.push(EdwInput { kind, a, b, c, d });
            }
        }
        3 => {
            // The mutation witness bundle (one tripwire per mutation).
            for (kind, a, b, c, d) in [
                (0u8, 0u8, 0u8, 0u8, 0u8),
                (1, 2, 0, 0, 0),
                (3, 1, 0, 0, 0),
                (2, 1, 0, 0, 0),
                (2, 2, 1, 0, 0),
                (2, 3, 2, 0, 0),
                (4, 0, 0, 0, 0),
                (5, 2, 0, 0, 0),
                (5, 2, 3, 0, 0),
            ] {
                inputs.push(EdwInput { kind, a, b, c, d });
            }
        }
        4 => {
            let n = g.int(2usize..=EDW_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(edw_input(g));
            }
        }
        _ => {
            inputs.push(edw_input(g));
        }
    }
    inputs.truncate(EDW_MAX_INPUTS);
    EdwCase { inputs }
}

fn shrink_edw(c: &EdwCase, visitor: &mut dyn FnMut(EdwCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: EdwCase,
                     visitor: &mut dyn FnMut(EdwCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(EdwCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => {
                    v.inputs[i].a = 0;
                    true
                }
                1 if old.b != 0 => {
                    v.inputs[i].b = 0;
                    true
                }
                2 if old.c != 0 => {
                    v.inputs[i].c = 0;
                    true
                }
                3 if old.d != 0 => {
                    v.inputs[i].d = 0;
                    true
                }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_edw(c: &EdwCase, g: &mut Source) -> EdwCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = edw_input(g);
    } else if m.inputs.len() < EDW_MAX_INPUTS {
        m.inputs.push(edw_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the ed_dirty_write slice, shrinker/mutator attached.
pub fn edw_gen() -> impl ephyra::Gen<Value = EdwCase> {
    gen_edw.with_shrink(shrink_edw).with_mutate(mutate_edw).boxed()
}

// ---- ROCK Slice 40: getty_ssc_irq (A2-1271) ----

/// One A2-1252 getty/stty ownership case. `kind` selects the sub-contract
/// and the payload bytes carry that contract's inputs:
///   0 parse:  a = stty argv shape
///   1 getty:  a = getty argv shape | holder << 5, c = slot presence mask
///             (bits 1..7), b = d = 0
///   2 stty:   a = stty argv shape | holder << 5, b = current command
///             register, c = current control register, d = presence mask
///   3 holder: a..d = four packed process rows (`kind << 6 | cmd index`);
///             row 4 is always the live self row (pid 104)
pub const GIR_MAX_INPUTS: usize = 8;
/// Pool sizes (the texts live in `getty_ssc_irq`).
pub const GIR_PARSE_POOL: usize = 32;
pub const GIR_GETTY_POOL: usize = 24;
pub const GIR_CMD_POOL: usize = 16;

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct GirInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct GirCase {
    pub inputs: Vec<GirInput>,
}

impl GirCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= GIR_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => {
                    (i.a as usize) < GIR_PARSE_POOL && i.b == 0 && i.c == 0 && i.d == 0
                }
                1 => {
                    ((i.a & 0x1F) as usize) < GIR_GETTY_POOL
                        && (i.a >> 5) <= 2
                        && i.b == 0
                        && i.c < 0x80
                        && i.d == 0
                }
                2 => {
                    ((i.a & 0x1F) as usize) < GIR_PARSE_POOL
                        && (i.a >> 5) <= 2
                        && i.d < 0x80
                }
                3 => [i.a, i.b, i.c, i.d]
                    .iter()
                    .all(|r| (r >> 6) <= 3 && ((r & 0x3F) as usize) < GIR_CMD_POOL),
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn gir_parse_input(g: &mut Source) -> GirInput {
    GirInput { kind: 0, a: g.int(0u8..GIR_PARSE_POOL as u8), b: 0, c: 0, d: 0 }
}

fn gir_getty_input(g: &mut Source) -> GirInput {
    GirInput {
        kind: 1,
        a: g.int(0u8..GIR_GETTY_POOL as u8) | (g.int(0u8..3) << 5),
        b: 0,
        c: *g.pick(&[0u8, 0x04, 0x24, 0x7E, 0x01, 0x7F]),
        d: 0,
    }
}

fn gir_stty_input(g: &mut Source) -> GirInput {
    GirInput {
        kind: 2,
        a: g.int(0u8..GIR_PARSE_POOL as u8) | (g.int(0u8..3) << 5),
        b: *g.pick(&[0u8, 0x0B, 0x01, 0x03, 0x09, 0xFF]),
        c: *g.pick(&[0u8, 0x00, 0x1E, 0x9E, 0x2E, 0xFF]),
        d: *g.pick(&[0u8, 0x04, 0x24, 0x7E, 0x7F]),
    }
}

fn gir_row(g: &mut Source) -> u8 {
    let (kind, idx) = *g.pick(&[
        (2u8, 0u8),
        (2, 1),
        (2, 2),
        (2, 3),
        (2, 4),
        (2, 5),
        (2, 6),
        (2, 7),
        (2, 8),
        (2, 9),
        (2, 10),
        (2, 11),
        (2, 12),
        (2, 13),
        (2, 14),
        (2, 15),
        (1, 0),
        (1, 4),
        (3, 0),
        (3, 4),
        (0, 0),
    ]);
    (kind << 6) | idx
}

fn gir_holder_input(g: &mut Source) -> GirInput {
    GirInput {
        kind: 3,
        a: gir_row(g),
        b: gir_row(g),
        c: gir_row(g),
        d: gir_row(g),
    }
}

fn gir_input(g: &mut Source) -> GirInput {
    match g.int(0u32..4) {
        0 => gir_parse_input(g),
        1 => gir_getty_input(g),
        2 => gir_stty_input(g),
        _ => gir_holder_input(g),
    }
}

fn gen_gir(g: &mut Source) -> GirCase {
    let mut inputs: Vec<GirInput> = Vec::new();
    match g.int(0u32..7) {
        0 => {
            // The stty_parse surface: the first half of the argv pool.
            for a in 0..8u8 {
                inputs.push(GirInput { kind: 0, a, b: 0, c: 0, d: 0 });
            }
        }
        1 => {
            // The rest of the pool, including the error shapes.
            for a in 24..32u8 {
                inputs.push(GirInput { kind: 0, a, b: 0, c: 0, d: 0 });
            }
            for a in [12u8, 18, 19, 21, 22, 23] {
                inputs.push(GirInput { kind: 0, a, b: 0, c: 0, d: 0 });
            }
        }
        2 => {
            // The getty gate corners: the holder, -F and the self pid.
            for (shape, holder, presence) in [
                (0u8, 0u8, 0x04u8),
                (0, 1, 0x04),
                (3, 1, 0x04),
                (0, 2, 0x04),
                (14, 0, 0x04),
                (8, 0, 0x04),
                (2, 1, 0x04),
                (7, 0, 0x04),
            ] {
                inputs.push(GirInput { kind: 1, a: shape | (holder << 5), b: 0, c: presence, d: 0 });
            }
        }
        3 => {
            // The stty main line: -F, the register corners and the report
            // path (a console-only shape never touches the registers).
            for (shape, holder, cmd, ctl, presence) in [
                (8u8, 0u8, 0x00u8, 0x00u8, 0x04u8),
                (8, 1, 0x00, 0x00, 0x04),
                (14, 1, 0x00, 0x00, 0x04),
                (8, 2, 0x00, 0x00, 0x04),
                (8, 0, 0x0B, 0x1E, 0x04),
                (8, 0, 0x03, 0x9E, 0x04),
                (1, 1, 0x00, 0x00, 0x00),
                (1, 0, 0x00, 0x00, 0x00),
            ] {
                inputs.push(GirInput { kind: 2, a: shape | (holder << 5), b: cmd, c: ctl, d: presence });
            }
        }
        4 => {
            // Holder row tables: netd/pppnetd first, later, unused,
            // unreadable, and only the self row.
            inputs.push(GirInput { kind: 3, a: (2 << 6) | 0, b: (2 << 6) | 1, c: (2 << 6) | 2, d: 0 });
            inputs.push(GirInput { kind: 3, a: (2 << 6) | 4, b: (2 << 6) | 5, c: (2 << 6) | 13, d: (1 << 6) | 0 });
            inputs.push(GirInput { kind: 3, a: (2 << 6) | 14, b: (2 << 6) | 15, c: (2 << 6) | 7, d: (3 << 6) | 0 });
            inputs.push(GirInput { kind: 3, a: (1 << 6) | 4, b: (0 << 6) | 0, c: (3 << 6) | 4, d: (2 << 6) | 2 });
            inputs.push(GirInput { kind: 3, a: (2 << 6) | 6, b: (2 << 6) | 10, c: (2 << 6) | 12, d: (2 << 6) | 11 });
            inputs.push(GirInput { kind: 3, a: (2 << 6) | 8, b: (2 << 6) | 9, c: (2 << 6) | 3, d: (3 << 6) | 0 });
        }
        5 => {
            let n = g.int(2usize..=GIR_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(gir_input(g));
            }
        }
        _ => {
            inputs.push(gir_input(g));
        }
    }
    inputs.truncate(GIR_MAX_INPUTS);
    GirCase { inputs }
}

fn shrink_gir(c: &GirCase, visitor: &mut dyn FnMut(GirCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: GirCase,
                     visitor: &mut dyn FnMut(GirCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(GirCase { inputs }, visitor)?;
    }
    // Pull pool indices toward the first entry so a failure can shrink to
    // the smallest input that still shows it.
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pull = |old: &GirInput, field: usize| -> Option<GirInput> {
                let mut n = old.clone();
                match field {
                    0 if old.a != 0 => n.a = 0,
                    1 if old.b != 0 => n.b = 0,
                    2 if old.c != 0 => n.c = 0,
                    3 if old.d != 0 => n.d = 0,
                    _ => return None,
                }
                Some(n)
            };
            match pull(&old, field) {
                Some(n) => v.inputs[i] = n,
                None => continue,
            }
            try_visit(v, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_gir(c: &GirCase, g: &mut Source) -> GirCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = gir_input(g);
    } else if m.inputs.len() < GIR_MAX_INPUTS {
        m.inputs.push(gir_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the getty_ssc_irq slice, shrinker/mutator attached.
pub fn gir_gen() -> impl ephyra::Gen<Value = GirCase> {
    gen_gir.with_shrink(shrink_gir).with_mutate(mutate_gir).boxed()
}

// ---- tmpfs_dispatch_ops slice (A2-1273) ----

/// Upper bound on cases per `TdoCase` (witness bundle needs 6 scenarios).
pub const TDO_MAX_INPUTS: usize = 8;

/// One tmpfs dispatch scenario. `kind` selects:
///   0 basic_rw (a len/seed idx, b overwrite, c sparse gap)
///   1 truncate_free   2 unlink_rename   3 inode_exhaust
///   4 page_exhaust    5 stat_dir (a count idx)
///   6 flat_and_gap (b ro-exec corner)   7 mixed LCG sequence
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TdoInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TdoCase {
    pub inputs: Vec<TdoInput>,
}

impl TdoCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= TDO_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0 => i.a <= 4 && i.b <= 1 && i.c <= 1 && i.d == 0,
                    5 => i.a <= 4 && i.b == 0 && i.c == 0 && i.d == 0,
                    6 => i.a == 0 && i.b <= 1 && i.c == 0 && i.d == 0,
                    7 => i.a <= 9 && i.b <= 255 && i.c <= 255 && i.d <= 255,
                    1 | 2 | 3 | 4 => i.a == 0 && i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn tdo_input(g: &mut Source) -> TdoInput {
    let kind = g.int(0u8..=7);
    match kind {
        0 => TdoInput { kind, a: g.int(0u8..=4), b: g.int(0u8..=1), c: g.int(0u8..=1), d: 0 },
        5 => TdoInput { kind, a: g.int(0u8..=4), b: 0, c: 0, d: 0 },
        6 => TdoInput { kind, a: 0, b: g.int(0u8..=1), c: 0, d: 0 },
        7 => TdoInput { kind, a: g.int(0u8..=9), b: g.int(0u8..=255), c: g.int(0u8..=255), d: g.int(0u8..=255) },
        _ => TdoInput { kind, a: 0, b: 0, c: 0, d: 0 },
    }
}

fn gen_tdo(g: &mut Source) -> TdoCase {
    let mut inputs: Vec<TdoInput> = Vec::new();
    match g.int(0u32..5) {
        0 => {
            // Mutation witness bundle (one tripwire per mutation).
            for (kind, a, b, c, d) in [(0u8, 1u8, 0u8, 0u8, 0u8), (1, 0, 0, 0, 0), (2, 0, 0, 0, 0), (3, 0, 0, 0, 0), (4, 0, 0, 0, 0), (6, 0, 0, 0, 0)] {
                inputs.push(TdoInput { kind, a, b, c, d });
            }
        }
        1 => {
            for (kind, a, b, c, d) in [(0u8, 0u8, 0u8, 0u8, 0u8), (0, 2, 1, 0, 0), (0, 3, 0, 1, 0), (5, 2, 0, 0, 0), (5, 4, 0, 0, 0), (6, 0, 1, 0, 0), (1, 0, 0, 0, 0), (7, 3, 9, 9, 9)] {
                inputs.push(TdoInput { kind, a, b, c, d });
            }
        }
        2 => {
            // Deterministic per-kind representatives:
            inputs = vec![
                TdoInput { kind: 0, a: 4, b: 1, c: 1, d: 0 },
                TdoInput { kind: 5, a: 0, b: 0, c: 0, d: 0 },
                TdoInput { kind: 5, a: 1, b: 0, c: 0, d: 0 },
                TdoInput { kind: 5, a: 3, b: 0, c: 0, d: 0 },
                TdoInput { kind: 7, a: 1, b: 2, c: 3, d: 4 },
                TdoInput { kind: 7, a: 9, b: 200, c: 100, d: 50 },
            ];
        }
        3 => {
            let n = g.int(2usize..=TDO_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(tdo_input(g));
            }
        }
        _ => {
            inputs.push(tdo_input(g));
        }
    }
    inputs.truncate(TDO_MAX_INPUTS);
    TdoCase { inputs }
}

fn shrink_tdo(c: &TdoCase, visitor: &mut dyn FnMut(TdoCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: TdoCase, visitor: &mut dyn FnMut(TdoCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(TdoCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_tdo(c: &TdoCase, g: &mut Source) -> TdoCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = tdo_input(g);
    } else if m.inputs.len() < TDO_MAX_INPUTS {
        m.inputs.push(tdo_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the tmpfs_dispatch_ops slice, shrinker/mutator attached.
pub fn tdo_gen() -> impl ephyra::Gen<Value = TdoCase> {
    gen_tdo.with_shrink(shrink_tdo).with_mutate(mutate_tdo).boxed()
}

// ---- telnet_iac_codec slice (A2-1275) ----

/// Upper bound on cases per `TioCase` (witness bundle needs 6 scenarios).
pub const TIO_MAX_INPUTS: usize = 8;

/// One telnet IAC scenario. `kind` selects:
///   0 cr_handling (a engine, b pattern)  1 client_negotiation (b pattern)
///   2 server_negotiation (b pattern)     3 subnegotiation (a engine, b pattern)
///   4 random_stream (a engine, b/c/d LCG seed+len)  5 escape_outbound (a engine, b telnet_mode, c pattern)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TioInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TioCase {
    pub inputs: Vec<TioInput>,
}

impl TioCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= TIO_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0 => i.a <= 1 && i.b <= 3 && i.c == 0 && i.d == 0,
                    1 => i.a <= 1 && i.b <= 3 && i.c == 0 && i.d == 0,
                    2 => i.a <= 1 && i.b <= 3 && i.c == 0 && i.d == 0,
                    3 => i.a <= 1 && i.b <= 3 && i.c == 0 && i.d == 0,
                    4 => i.a <= 1,
                    5 => i.a <= 1 && i.b <= 1 && i.c <= 2 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn tio_input(g: &mut Source) -> TioInput {
    let kind = g.int(0u8..=5);
    match kind {
        1 => TioInput { kind, a: 0, b: g.int(0u8..=3), c: 0, d: 0 },
        2 => TioInput { kind, a: 1, b: g.int(0u8..=3), c: 0, d: 0 },
        4 => TioInput { kind, a: g.int(0u8..=1), b: g.int(0u8..=255), c: g.int(0u8..=255), d: g.int(0u8..=255) },
        5 => TioInput { kind, a: g.int(0u8..=1), b: g.int(0u8..=1), c: g.int(0u8..=2), d: 0 },
        _ => TioInput { kind, a: g.int(0u8..=1), b: g.int(0u8..=3), c: 0, d: 0 },
    }
}

fn gen_tio(g: &mut Source) -> TioCase {
    let mut inputs: Vec<TioInput> = Vec::new();
    match g.int(0u32..5) {
        0 => {
            // Mutation witness bundle (one tripwire per mutation).
            for (kind, a, b, c, d) in [(0u8, 0u8, 0u8, 0u8, 0u8), (1, 0, 0, 0, 0), (2, 0, 0, 0, 0), (3, 0, 0, 0, 0), (0, 1, 0, 0, 0), (5, 1, 1, 0, 0)] {
                inputs.push(TioInput { kind, a, b, c, d });
            }
        }
        1 => {
            for (kind, a, b, c, d) in [(0u8, 0u8, 1u8, 0u8, 0u8), (0, 1, 2, 0, 0), (1, 0, 1, 0, 0), (2, 1, 1, 0, 0), (3, 1, 1, 0, 0), (4, 0, 7, 3, 9), (5, 0, 0, 0, 0), (5, 1, 0, 1, 0)] {
                inputs.push(TioInput { kind, a, b, c, d });
            }
        }
        2 => {
            inputs = vec![
                TioInput { kind: 0, a: 1, b: 3, c: 0, d: 0 },
                TioInput { kind: 1, a: 0, b: 3, c: 0, d: 0 },
                TioInput { kind: 2, a: 1, b: 3, c: 0, d: 0 },
                TioInput { kind: 3, a: 0, b: 3, c: 0, d: 0 },
                TioInput { kind: 4, a: 1, b: 200, c: 100, d: 50 },
                TioInput { kind: 5, a: 1, b: 1, c: 2, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=TIO_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(tio_input(g));
            }
        }
        _ => {
            inputs.push(tio_input(g));
        }
    }
    inputs.truncate(TIO_MAX_INPUTS);
    TioCase { inputs }
}

fn shrink_tio(c: &TioCase, visitor: &mut dyn FnMut(TioCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: TioCase, visitor: &mut dyn FnMut(TioCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(TioCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_tio(c: &TioCase, g: &mut Source) -> TioCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = tio_input(g);
    } else if m.inputs.len() < TIO_MAX_INPUTS {
        m.inputs.push(tio_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the telnet_iac_codec slice, shrinker/mutator attached.
pub fn tio_gen() -> impl ephyra::Gen<Value = TioCase> {
    gen_tio.with_shrink(shrink_tio).with_mutate(mutate_tio).boxed()
}

// ---- ROCK Slice 43: inetd_conf_parse (A2-1276) ----

/// Maximum `/etc/inetd.conf` text the case model generates (the harness
/// buffer is 8 KiB; the guest LINE_MAX is 200 and long-line cases sit at
/// and just past that bound).
pub const ICP_MAX_TEXT: usize = 600;

/// One `/etc/inetd.conf` text: arbitrary non-NUL bytes (a `0x80` byte is
/// the high-bit NUL and masks to an embedded `0x00` in the parser).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct IcpCase {
    pub text: Vec<u8>,
}

impl IcpCase {
    pub fn new(text: &[u8]) -> Self {
        IcpCase { text: text.to_vec() }
    }
    pub fn in_support(&self) -> bool {
        self.text.len() <= ICP_MAX_TEXT && !self.text.contains(&0)
    }
    pub fn size(&self) -> u64 {
        self.text.len() as u64 + 1
    }
}

fn icp_term(g: &mut Source) -> &'static [u8] {
    match g.int(0u32..4) {
        0 => b"\n",
        1 => b"\r",
        2 => b"\r\n",
        _ => b"",
    }
}

fn icp_valid_line(g: &mut Source) -> Vec<u8> {
    let ports = ["23", "80", "1", "65535", "40000", "0023", "+23", "007"];
    let protos = ["tcp", "TCP", "Tcp", "tCp"];
    let progs = ["/bin/telnetd", "/bin/msh", "/x", "//svc", "/bin/httpd"];
    let args = ["-r", "/www", "-l", "a", "/tmp/x", "--x", "09"];
    let mut l = Vec::new();
    l.extend_from_slice(ports[g.index(ports.len())].as_bytes());
    l.push(b' ');
    l.extend_from_slice(protos[g.index(protos.len())].as_bytes());
    l.push(b' ');
    l.extend_from_slice(progs[g.index(progs.len())].as_bytes());
    let nargs = g.int(0usize..=3);
    for _ in 0..nargs {
        l.push(b' ');
        l.extend_from_slice(args[g.index(args.len())].as_bytes());
    }
    let t = icp_term(g);
    l.extend_from_slice(t);
    l
}

fn icp_reject_line(g: &mut Source) -> Vec<u8> {
    match g.int(0u32..9) {
        0 => b"0 tcp /bin/x\n".to_vec(),
        1 => b"65536 tcp /bin/x\n".to_vec(),
        2 => b"99999999999999999999 tcp /bin/x\n".to_vec(),
        3 => b"x tcp /bin/x\n".to_vec(),
        4 => b"23 udp /bin/x\n".to_vec(),
        5 => b"23 tcp bin/x\n".to_vec(),
        6 => b"23 tcp\n".to_vec(),
        7 => b"23 tcp /x a b c d e f\n".to_vec(),
        _ => b"23 tcp /x # inline\n".to_vec(),
    }
}

fn gen_icp(g: &mut Source) -> IcpCase {
    let mut t: Vec<u8> = Vec::new();
    match g.int(0u32..12) {
        0 => {}
        1 => t.extend_from_slice(&icp_valid_line(g)),
        2 => {
            let n = g.int(2usize..=4);
            for i in 0..n {
                let port = 20 + i as u32 * 7 + g.int(0u32..5);
                t.extend_from_slice(format!("{port} tcp /bin/svc{i} -a{i}\n").as_bytes());
            }
        }
        3 => t.extend_from_slice(b"23 tcp /bin/a\n23 tcp /bin/b\n"),
        4 => {
            for p in 1..=5u32 {
                t.extend_from_slice(format!("{p} tcp /bin/svc{p}\n").as_bytes());
            }
        }
        5 => {
            let n = g.int(1usize..=3);
            for _ in 0..n {
                t.extend_from_slice(&icp_reject_line(g));
            }
        }
        6 => {
            let n = g.int(1usize..=6);
            for i in 0..n {
                match g.int(0u32..3) {
                    0 => t.extend_from_slice(b"# comment line\n"),
                    1 => t.extend_from_slice(b"   \t  \n"),
                    _ => {
                        let port = 30 + i as u32;
                        t.extend_from_slice(
                            format!("{port} tcp /bin/c{i} # inline tail\n").as_bytes(),
                        );
                    }
                }
            }
        }
        7 => {
            let n = g.int(1usize..=3);
            for i in 0..n {
                let port = 40 + i as u32;
                let body = format!("{port} tcp /bin/r{i}");
                t.extend_from_slice(body.as_bytes());
                t.extend_from_slice(icp_term(g));
            }
        }
        8 => {
            let base = icp_valid_line(g);
            let hi = g.bool();
            for b in base {
                if hi {
                    t.push(b | 0x80);
                } else {
                    t.push(b);
                }
            }
            if g.int(0u32..4) == 0 {
                t.push(0x80); // masks to an embedded NUL in the line
            }
        }
        9 => {
            // Long line: a padded comment or a padded valid line.
            let k = *g.pick(&[198usize, 199, 200, 201, 250]);
            if g.bool() {
                t.extend_from_slice(b"# ");
                t.extend(std::iter::repeat(b'a').take(k - 2));
            } else {
                t.extend_from_slice(b"23 tcp /bin/msh ");
                t.extend(std::iter::repeat(b'a').take(k - 18));
            }
            t.extend_from_slice(icp_term(g));
        }
        10 => {
            // Token-length bounds: 63/64-byte program, 31/32-byte arg.
            let prog_len = *g.pick(&[62usize, 63, 64, 65]);
            t.extend_from_slice(b"23 tcp /");
            t.extend(std::iter::repeat(b'p').take(prog_len - 1));
            if g.bool() {
                let arg_len = *g.pick(&[30usize, 31, 32, 33]);
                t.push(b' ');
                t.extend(std::iter::repeat(b'a').take(arg_len));
            }
            t.extend_from_slice(icp_term(g));
        }
        11 => {
            // Field-count bounds: 5..17 fields.
            let extra = g.int(2usize..=15);
            t.extend_from_slice(b"23 tcp /x");
            for i in 0..extra {
                t.push(b' ');
                t.extend_from_slice(format!("g{i}").as_bytes());
            }
            t.extend_from_slice(icp_term(g));
        }
        _ => {
            // Random token grammar, terminators and an occasional high bit.
            let lines = g.int(1usize..=5);
            for _ in 0..lines {
                let fields = g.int(1usize..=7);
                for f in 0..fields {
                    if f > 0 {
                        t.push(b' ');
                    }
                    let tok = *g.pick(&[
                        "23", "0", "65536", "tcp", "udp", "/x", "bin/x", "#", "a", "+7",
                    ]);
                    t.extend_from_slice(tok.as_bytes());
                }
                t.extend_from_slice(icp_term(g));
            }
            if g.int(0u32..5) == 0 {
                t = t.iter().map(|b| b | 0x80).collect();
            }
        }
    }
    t.truncate(ICP_MAX_TEXT);
    IcpCase { text: t }
}

fn shrink_icp(c: &IcpCase, visitor: &mut dyn FnMut(IcpCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: IcpCase,
                     visitor: &mut dyn FnMut(IcpCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    try_visit(IcpCase { text: Vec::new() }, visitor)?;
    if c.text.len() > 1 {
        try_visit(
            IcpCase { text: c.text[..c.text.len() / 2].to_vec() },
            visitor,
        )?;
        try_visit(
            IcpCase { text: c.text[c.text.len() / 2..].to_vec() },
            visitor,
        )?;
    }
    // Drop one line (with its terminator).
    let mut start = 0usize;
    for i in 0..=c.text.len() {
        let brk = i == c.text.len() || c.text[i] == b'\n' || c.text[i] == b'\r';
        if brk {
            if i > start {
                let mut t = c.text[..start].to_vec();
                t.extend_from_slice(&c.text[i..]);
                try_visit(IcpCase { text: t }, visitor)?;
            }
            start = i + 1;
        }
    }
    // Drop single bytes (bounded).
    for i in 0..c.text.len().min(24) {
        let mut t = c.text.clone();
        t.remove(i);
        try_visit(IcpCase { text: t }, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_icp(c: &IcpCase, g: &mut Source) -> IcpCase {
    let mut m = c.clone();
    match g.int(0u32..6) {
        0 => {
            if !m.text.is_empty() {
                let i = g.int(0usize..m.text.len());
                m.text[i] ^= 0x80;
            }
        }
        1 => {
            if !m.text.is_empty() {
                let i = g.int(0usize..m.text.len());
                m.text[i] = *g.pick(&[b' ', b'\t', b'\r', b'\n', b'#', b'/', b'0', b'9', b't', b'x']);
            }
        }
        2 => {
            let i = g.int(0usize..=m.text.len());
            m.text.insert(i, *g.pick(&[b' ', b'\r', b'\n', b'#', b'0', b'/']));
        }
        3 => {
            if !m.text.is_empty() {
                let i = g.int(0usize..m.text.len());
                m.text.remove(i);
            }
        }
        4 => {
            let i = g.int(0usize..=m.text.len());
            let n = g.int(1usize..9);
            let end = (i + n).min(m.text.len());
            let chunk = m.text[i..end].to_vec();
            m.text.splice(i..i, chunk);
        }
        _ => m.text.extend_from_slice(b"23 tcp /bin/x -v\n"),
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the inetd_conf_parse slice, shrinker/mutator attached.
pub fn icp_gen() -> impl ephyra::Gen<Value = IcpCase> {
    gen_icp.with_shrink(shrink_icp).with_mutate(mutate_icp).boxed()
}

// ---- rc_conf_parse slice (A2-1278) ----

/// Upper bound on cases per `RcpCase` (witness bundle needs 8 scenarios).
pub const RCP_MAX_INPUTS: usize = 8;

/// One rc_conf scenario. `kind` selects:
///   0 parse (a pattern 0..20)  1 boot_runlevel (a 0..7)
///   2 getty_should_boot (a pattern, b banks-idx, c ssc)
///   3 service_lookup (a pattern)  4 set_enable (a pattern)
///   5 parse_pid (a pattern)  6 name_ok (a pattern)  7 random_parse (b/c/d seed)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct RcpInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct RcpCase {
    pub inputs: Vec<RcpInput>,
}

impl RcpCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= RCP_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0 => i.a <= 20 && i.b == 0 && i.c == 0 && i.d == 0,
                    1 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    2 => i.a <= 4 && i.b <= 3 && i.c <= 1 && i.d == 0,
                    3 => i.a <= 16 && i.b == 0 && i.c == 0 && i.d == 0,
                    4 => i.a <= 10 && i.b == 0 && i.c == 0 && i.d == 0,
                    5 => i.a <= 11 && i.b == 0 && i.c == 0 && i.d == 0,
                    6 => i.a <= 16 && i.b == 0 && i.c == 0 && i.d == 0,
                    7 => i.a == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn rcp_input(g: &mut Source) -> RcpInput {
    let kind = g.int(0u8..=7);
    match kind {
        0 => RcpInput { kind, a: g.int(0u8..=20), b: 0, c: 0, d: 0 },
        1 => RcpInput { kind, a: g.int(0u8..=7), b: 0, c: 0, d: 0 },
        2 => RcpInput { kind, a: g.int(0u8..=4), b: g.int(0u8..=3), c: g.int(0u8..=1), d: 0 },
        3 => RcpInput { kind, a: g.int(0u8..=16), b: 0, c: 0, d: 0 },
        4 => RcpInput { kind, a: g.int(0u8..=10), b: 0, c: 0, d: 0 },
        5 => RcpInput { kind, a: g.int(0u8..=11), b: 0, c: 0, d: 0 },
        6 => RcpInput { kind, a: g.int(0u8..=16), b: 0, c: 0, d: 0 },
        _ => RcpInput { kind, a: 0, b: g.int(0u8..=255), c: g.int(0u8..=255), d: g.int(0u8..=255) },
    }
}

fn gen_rcp(g: &mut Source) -> RcpCase {
    let mut inputs: Vec<RcpInput> = Vec::new();
    match g.int(0u32..5) {
        0 => {
            // Mutation witness bundle (one tripwire per mutation).
            for (kind, a, b, c, d) in [(0u8, 0u8, 0u8, 0u8, 0u8), (0, 3, 0, 0, 0), (0, 6, 0, 0, 0), (0, 5, 0, 0, 0), (0, 14, 0, 0, 0), (4, 0, 0, 0, 0), (4, 6, 0, 0, 0), (1, 1, 0, 0, 0)] {
                inputs.push(RcpInput { kind, a, b, c, d });
            }
        }
        1 => {
            for (kind, a, b, c, d) in [(0u8, 1u8, 0u8, 0u8, 0u8), (0, 2, 0, 0, 0), (0, 15, 0, 0, 0), (0, 16, 0, 0, 0), (1, 3, 0, 0, 0), (2, 4, 3, 1, 0), (4, 2, 0, 0, 0), (5, 5, 0, 0, 0)] {
                inputs.push(RcpInput { kind, a, b, c, d });
            }
        }
        2 => {
            inputs = vec![
                RcpInput { kind: 0, a: 10, b: 0, c: 0, d: 0 },
                RcpInput { kind: 0, a: 11, b: 0, c: 0, d: 0 },
                RcpInput { kind: 0, a: 13, b: 0, c: 0, d: 0 },
                RcpInput { kind: 3, a: 12, b: 0, c: 0, d: 0 },
                RcpInput { kind: 4, a: 4, b: 0, c: 0, d: 0 },
                RcpInput { kind: 5, a: 9, b: 0, c: 0, d: 0 },
                RcpInput { kind: 2, a: 0, b: 2, c: 1, d: 0 },
                RcpInput { kind: 7, a: 0, b: 7, c: 3, d: 9 },
            ];
        }
        3 => {
            let n = g.int(2usize..=RCP_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(rcp_input(g));
            }
        }
        _ => {
            inputs.push(rcp_input(g));
        }
    }
    inputs.truncate(RCP_MAX_INPUTS);
    RcpCase { inputs }
}

fn shrink_rcp(c: &RcpCase, visitor: &mut dyn FnMut(RcpCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: RcpCase, visitor: &mut dyn FnMut(RcpCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(RcpCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_rcp(c: &RcpCase, g: &mut Source) -> RcpCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = rcp_input(g);
    } else if m.inputs.len() < RCP_MAX_INPUTS {
        m.inputs.push(rcp_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the rc_conf_parse slice, shrinker/mutator attached.
pub fn rcp_gen() -> impl ephyra::Gen<Value = RcpCase> {
    gen_rcp.with_shrink(shrink_rcp).with_mutate(mutate_rcp).boxed()
}

// ---- ROCK Slice 45: httpd_core_parse (A2-1280) ----

/// The most ops a generated case carries (one harness process per case).
pub const HCP_MAX_OPS: usize = 5;
/// The longest request text or path the model generates.
pub const HCP_MAX_BYTES: usize = 4096;
/// The largest output cap a case asks for; the page records are compared
/// in full up to this many bytes.
pub const HCP_MAX_CAP: i32 = 2048;
/// The largest canned snapshot field value.
pub const HCP_MAX_FIELD: u64 = 0xFFFF_FFFF_FFFF;

/// One item of a `httpd_put` / `httpd_putu` / `httpd_putc` sequence.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum HcpPut {
    U(u64),
    S(Vec<u8>),
    C(u8),
}

/// The snapshot the two pages render (`struct httpd_snap`).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HcpSnap {
    pub hostname: Option<Vec<u8>>,
    /// ticks, banks_total, banks_free, syscalls, switches, spawns, forks,
    /// mli_reads, mli_writes, pipe_reads, pipe_writes, procs,
    /// serial_overruns, tmpfs_dirs, tmpfs_bytes, requests, posts,
    /// rejects, guest_files, guest_bytes.
    pub v: [u64; 20],
}

impl Default for HcpSnap {
    fn default() -> Self {
        HcpSnap { hostname: None, v: [0; 20] }
    }
}

/// One call into the pinned header (each op is one nonce line of the
/// harness script and one compared record). Redacted strings never carry
/// an embedded NUL that the C string would truncate silently, except the
/// ones the parser is supposed to see (Parse text, Route path).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum HcpOp {
    Parse {
        text: Vec<u8>,
    },
    Route {
        path: Vec<u8>,
    },
    Ci {
        s: Vec<u8>,
        n: usize,
        lit: Vec<u8>,
    },
    Head {
        code: i32,
        ctype: Option<Vec<u8>>,
        bodylen: i64,
        cap: i32,
    },
    Error {
        code: i32,
        cap: i32,
    },
    Put {
        cap: i32,
        items: Vec<HcpPut>,
    },
    Page {
        which: u8,
        cap: i32,
        snap: HcpSnap,
    },
}

impl HcpOp {
    pub fn size(&self) -> u64 {
        match self {
            HcpOp::Parse { text } => text.len() as u64 + 1,
            HcpOp::Route { path } => path.len() as u64 + 1,
            HcpOp::Ci { s, lit, .. } => (s.len() + lit.len()) as u64 + 1,
            HcpOp::Head { .. } => 3,
            HcpOp::Error { .. } => 2,
            HcpOp::Put { items, .. } => items.len() as u64 + 1,
            HcpOp::Page { .. } => 4,
        }
    }
}

/// One httpd_core_parse case: a short op script. The generator keeps
/// strings inside the harness buffers (request 65536, path 8192).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HcpCase {
    pub ops: Vec<HcpOp>,
}

impl HcpCase {
    pub fn new(ops: Vec<HcpOp>) -> Self {
        HcpCase { ops }
    }
    pub fn in_support(&self) -> bool {
        if self.ops.len() > HCP_MAX_OPS {
            return false;
        }
        self.ops.iter().all(|op| match op {
            HcpOp::Parse { text } => text.len() <= HCP_MAX_BYTES,
            HcpOp::Route { path } => path.len() <= HCP_MAX_BYTES,
            HcpOp::Ci { s, n, lit } => {
                s.len() <= HCP_MAX_BYTES && lit.len() <= 64 && *n <= s.len()
            }
            HcpOp::Head { code, ctype, bodylen, cap } => {
                (0..=9999).contains(code)
                    && (-1..=1_000_000_000).contains(bodylen)
                    && (0..=HCP_MAX_CAP).contains(cap)
                    && ctype.as_ref().map(|c| c.len() <= 64).unwrap_or(true)
            }
            HcpOp::Error { code, cap } => {
                (0..=9999).contains(code) && (0..=HCP_MAX_CAP).contains(cap)
            }
            HcpOp::Put { cap, items } => {
                (0..=HCP_MAX_CAP).contains(cap)
                    && !items.is_empty()
                    && items.len() <= 8
                    && items.iter().all(|i| match i {
                        HcpPut::S(b) => b.len() <= 64,
                        _ => true,
                    })
            }
            HcpOp::Page { which, cap, snap } => {
                *which <= 1
                    && (0..=HCP_MAX_CAP).contains(cap)
                    && snap.hostname.as_ref().map(|h| h.len() <= 64).unwrap_or(true)
            }
        })
    }
    pub fn size(&self) -> u64 {
        self.ops.iter().map(|o| o.size()).sum::<u64>() + 1
    }
}

fn hcp_term(g: &mut Source) -> &'static [u8] {
    match g.int(0u32..5) {
        0 => b"\r\n",
        1 => b"\n",
        2 => b"\r",
        3 => b" ",
        _ => b"",
    }
}

fn hcp_path(g: &mut Source) -> Vec<u8> {
    let pool: [&[u8]; 16] = [
        b"/",
        b"/index.html",
        b"/metrics",
        b"/status",
        b"/guestbook",
        b"/x",
        b"/..",
        b"/a/../b",
        b"/a..b",
        b"/a.b",
        b"/%2e%2e",
        b"//",
        b"/INDEX.HTML",
        b"/long/path/that/does/not/exist",
        b"/a\x00..",
        b"/.hidden",
    ];
    if g.int(0u32..3) == 0 {
        let n = *g.pick(&[158usize, 159, 160, 161]);
        let mut p = b"/".to_vec();
        p.extend(std::iter::repeat(b'a').take(n));
        return p;
    }
    pool[g.index(pool.len())].to_vec()
}

fn hcp_request(g: &mut Source) -> Vec<u8> {
    match g.int(0u32..14) {
        0 => b"GET / HTTP/1.0\r\n\r\n".to_vec(),
        1 => b"GET / HTTP/1.0\n".to_vec(),
        2 => b"HEAD /index.html HTTP/1.1\r\n".to_vec(),
        3 => b"GET /x?y=1 HTTP/1.0\n".to_vec(),
        4 => b"POST /guestbook HTTP/1.0\r\nContent-Length: 5\r\n\
              Content-Type: application/x-www-form-urlencoded\r\n\r\nabcde"
            .to_vec(),
        5 => b"POST / HTTP/1.0\r\nContent-Length: 32768\r\n\r\n".to_vec(),
        6 => b"POST / HTTP/1.0\r\nContent-Length: abc\r\n\r\n".to_vec(),
        7 => {
            // Random method, path, version and terminator.
            let methods: [&[u8]; 8] = [
                b"GET", b"HEAD", b"POST", b"PUT", b"get", b"DELETE", b"G", b"",
            ];
            let versions: [&[u8]; 6] =
                [b"HTTP/1.0", b"HTTP/1.1", b"HTTP/1.", b"HTTP/1", b"XYZ", b""];
            let mut t = methods[g.index(methods.len())].to_vec();
            t.push(b' ');
            t.extend_from_slice(&hcp_path(g));
            let v = versions[g.index(versions.len())];
            if !v.is_empty() {
                t.push(b' ');
                t.extend_from_slice(v);
            }
            t.extend_from_slice(hcp_term(g));
            t
        }
        8 => {
            // Header shapes.
            let mut t = if g.bool() { b"POST".to_vec() } else { b"GET".to_vec() };
            t.extend_from_slice(b" /guestbook HTTP/1.0\r\n");
            let headers: [&[u8]; 6] = [
                b"Content-Length: 5\r\n",
                b"content-length: 0\r\n",
                b"Content-Length: 65535\r\n",
                b"Content-Length: 65536\r\n",
                b"Content-Type: application/x-www-form-urlencoded\r\n",
                b"Content-Type: application/x-www-form-urlencodedxx\r\n",
            ];
            let n = g.int(1usize..=3);
            for _ in 0..n {
                t.extend_from_slice(headers[g.index(headers.len())]);
            }
            if g.bool() {
                t.extend_from_slice(b"\r\n");
            }
            t
        }
        9 => {
            // Long version / method boundaries.
            let mut t = b"GET ".to_vec();
            t.extend_from_slice(&hcp_path(g));
            t.push(b' ');
            let digits = g.int(0usize..=3);
            t.extend_from_slice(b"HTTP/");
            for _ in 0..digits {
                t.push(b'0' + g.int(0u32..10) as u8);
            }
            t.extend_from_slice(hcp_term(g));
            t
        }
        10 => {
            // High-bit and control bytes.
            let mut t = b"GET ".to_vec();
            let n = g.int(1usize..=8);
            for _ in 0..n {
                t.push(*g.pick(&[b'a', b'/', b'?', 0x80, 0x7F, b'\t', b'\x01', b'.']));
            }
            t.extend_from_slice(b" HTTP/1.0");
            t.extend_from_slice(hcp_term(g));
            t
        }
        11 => {
            // Truncated heads (no blank line, no terminator).
            let mut t = b"POST / HTTP/1.0\r\nContent-Length: ".to_vec();
            let n = g.int(0usize..=6);
            for _ in 0..n {
                t.push(b'0' + g.int(0u32..10) as u8);
            }
            t
        }
        12 => {
            // Random bytes from a small alphabet.
            let n = g.int(0usize..=40);
            (0..n)
                .map(|_| *g.pick(&[b'G', b'E', b'T', b' ', b'/', b'?', b'.', b'\r', b'\n', b'H', b'1', b'0', b':']))
                .collect()
        }
        _ => b"GET /index.html HTTP/1.0\r\n".to_vec(),
    }
}

fn gen_hcp_op(g: &mut Source) -> HcpOp {
    match g.int(0u32..7) {
        0 | 1 | 2 => HcpOp::Parse { text: hcp_request(g) },
        3 => HcpOp::Route { path: hcp_path(g) },
        4 => {
            let lits: [&[u8]; 6] = [
                b"content-length:",
                b"Content-Type:",
                b"content",
                b"",
                b"conTent-Length:",
                b"content-length:x",
            ];
            let s: Vec<u8> = if g.bool() {
                b"Content-Length: 5".to_vec()
            } else {
                b"content-type: text/plain".to_vec()
            };
            let lit = lits[g.index(lits.len())].to_vec();
            let n = if s.is_empty() || g.bool() {
                g.int(0usize..=s.len())
            } else {
                s.len()
            };
            HcpOp::Ci { s, lit, n }
        }
        5 => match g.int(0u32..3) {
            0 => HcpOp::Head {
                code: *g.pick(&[200, 400, 403, 404, 405, 413, 415, 429, 500, 503, 507, 0, 418]),
                ctype: if g.bool() {
                    None
                } else {
                    Some(
                        (*g.pick(&[&b"text/html"[..], b"text/plain", b"application/json", b""]))
                            .to_vec(),
                    )
                },
                bodylen: *g.pick(&[-1i64, 0, 1, 7, 1234, 0x7FFF, 0x8000, 1_000_000_000]),
                cap: *g.pick(&[0i32, 1, 2, 8, 17, 64, 200, 512, 1024, 2048]),
            },
            1 => HcpOp::Error {
                code: *g.pick(&[400, 403, 404, 405, 413, 415, 429, 500, 503, 507, 418]),
                cap: *g.pick(&[0i32, 1, 8, 32, 64, 160, 220, 300, 512]),
            },
            _ => {
                let mut items = Vec::new();
                let n = g.int(1usize..=3);
                for _ in 0..n {
                    items.push(match g.int(0u32..3) {
                        0 => HcpPut::U(*g.pick(&[
                            0u64,
                            1,
                            9,
                            10,
                            57,
                            99,
                            100,
                            999,
                            1000,
                            999_999_999,
                            1_000_000_000,
                            4_294_967_295,
                            4_294_967_296,
                            u64::MAX,
                        ])),
                        1 => HcpPut::S(
                            (*g.pick(&[
                                &b""[..],
                                b"x",
                                b"hello world",
                                b"0123456789",
                                b"Content-Type: ",
                                b"tail",
                            ]))
                            .to_vec(),
                        ),
                        _ => HcpPut::C(*g.pick(&[b'a', b'\n', b'\r', b'\0', b' ', 0x80])),
                    });
                }
                HcpOp::Put {
                    cap: *g.pick(&[0i32, 1, 2, 5, 16, 64, 255, 256, 512, 2048]),
                    items,
                }
            }
        },
        _ => {
            let mut snap = HcpSnap::default();
            snap.hostname = if g.bool() {
                None
            } else if g.bool() {
                Some(b"apple2e".to_vec())
            } else {
                Some(b"wozix.lan".to_vec())
            };
            for v in snap.v.iter_mut() {
                *v = match g.int(0u32..4) {
                    0 => 0,
                    1 => g.int(0u64..16),
                    2 => g.int(0u64..100_000),
                    _ => g.int(0u64..HCP_MAX_FIELD + 1),
                };
            }
            HcpOp::Page {
                which: g.int(0u32..2) as u8,
                cap: *g.pick(&[0i32, 1, 8, 64, 256, 512, 1024, 2048]),
                snap,
            }
        }
    }
}

fn gen_hcp(g: &mut Source) -> HcpCase {
    let n = g.int(1usize..=HCP_MAX_OPS);
    let mut ops = Vec::with_capacity(n);
    for _ in 0..n {
        ops.push(gen_hcp_op(g));
    }
    let mut c = HcpCase { ops };
    if !c.in_support() {
        c = HcpCase { ops: vec![generated_fallback(g)] };
    }
    c
}

fn generated_fallback(g: &mut Source) -> HcpOp {
    let pool: [&[u8]; 3] =
        [b"GET / HTTP/1.0\r\n\r\n", b"POST / HTTP/1.0\r\n\r\n", b"GET /..\r\n"];
    HcpOp::Parse { text: pool[g.index(3)].to_vec() }
}

fn shrink_hcp(c: &HcpCase, visitor: &mut dyn FnMut(HcpCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: HcpCase,
                     visitor: &mut dyn FnMut(HcpCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.in_support() && cand.size() < c.size() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    try_visit(HcpCase { ops: Vec::new() }, visitor)?;
    if c.ops.len() > 1 {
        try_visit(HcpCase { ops: c.ops[..c.ops.len() / 2].to_vec() }, visitor)?;
        try_visit(HcpCase { ops: c.ops[c.ops.len() / 2..].to_vec() }, visitor)?;
    }
    for i in 0..c.ops.len() {
        let mut ops = c.ops.clone();
        ops.remove(i);
        try_visit(HcpCase { ops }, visitor)?;
    }
    for i in 0..c.ops.len() {
        for shorter in shrink_hcp_op(&c.ops[i]) {
            let mut ops = c.ops.clone();
            ops[i] = shorter;
            try_visit(HcpCase { ops }, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn shrink_hcp_op(op: &HcpOp) -> Vec<HcpOp> {
    let mut out = Vec::new();
    match op {
        HcpOp::Parse { text } if text.len() > 1 => {
            out.push(HcpOp::Parse { text: text[..text.len() / 2].to_vec() });
            out.push(HcpOp::Parse { text: text[text.len() / 2..].to_vec() });
        }
        HcpOp::Route { path } if path.len() > 1 => {
            out.push(HcpOp::Route { path: path[..path.len() / 2].to_vec() });
            out.push(HcpOp::Route { path: path[path.len() / 2..].to_vec() });
        }
        HcpOp::Ci { s, n, lit } => {
            if *n > 0 {
                out.push(HcpOp::Ci { s: s.clone(), n: n - 1, lit: lit.clone() });
            }
            if !lit.is_empty() {
                out.push(HcpOp::Ci { s: s.clone(), n: *n, lit: lit[..lit.len() - 1].to_vec() });
            }
            if s.len() > 1 {
                let s2 = s[..s.len() - 1].to_vec();
                let n2 = (*n).min(s2.len());
                out.push(HcpOp::Ci { s: s2, n: n2, lit: lit.clone() });
            }
        }
        HcpOp::Put { cap, items } if items.len() > 1 || *cap > 1 => {
            if *cap > 1 {
                let mut it = items.clone();
                if let Some(HcpPut::U(v)) = it.first_mut() {
                    *v = 0;
                }
                out.push(HcpOp::Put { cap: cap / 2, items: it });
            }
            if items.len() > 1 {
                out.push(HcpOp::Put { cap: *cap, items: items[..items.len() - 1].to_vec() });
            }
        }
        HcpOp::Page { which, cap, snap } if *cap > 0 => {
            out.push(HcpOp::Page {
                which: *which,
                cap: cap / 2,
                snap: snap.clone(),
            });
        }
        _ => {}
    }
    out
}

fn mutate_hcp(c: &HcpCase, g: &mut Source) -> HcpCase {
    let mut m = c.clone();
    if m.ops.is_empty() {
        m.ops.push(gen_hcp_op(g));
    } else if m.ops.len() >= HCP_MAX_OPS || g.bool() {
        let i = g.int(0usize..m.ops.len());
        m.ops[i] = gen_hcp_op(g);
    } else {
        let i = g.int(0usize..=m.ops.len());
        let op = gen_hcp_op(g);
        m.ops.insert(i, op);
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the httpd_core_parse slice, shrinker/mutator attached.
pub fn hcp_gen() -> impl ephyra::Gen<Value = HcpCase> {
    gen_hcp.with_shrink(shrink_hcp).with_mutate(mutate_hcp).boxed()
}

// ---- telnet_iac_proto slice (A2-1283) ----

/// Upper bound on cases per `TipCase` (witness bundle needs 9 scenarios).
pub const TIP_MAX_INPUTS: usize = 10;

/// One telnet IAC scenario. `kind` selects:
///   0 server stream (a pattern 0..15)  1 client stream (a pattern 0..15)
///   2 server escape (a byte-table idx 0..7, b telnet_mode 0..1)
///   3 client escape-key (a byte-table idx 0..9, b esc 0..1)
///   4 parse_target (a pattern 0..11, b cap-idx 0..5)
///   5 random server stream (b/c/d seed)  6 random client stream (b/c/d seed)
///   7 chunk invariance (a pattern 0..15, b chunk 1..7; even=server, odd=client)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TipInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TipCase {
    pub inputs: Vec<TipInput>,
}

impl TipCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= TIP_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0 | 1 => i.a <= 15 && i.b == 0 && i.c == 0 && i.d == 0,
                    2 => i.a <= 7 && i.b <= 1 && i.c == 0 && i.d == 0,
                    3 => i.a <= 9 && i.b <= 1 && i.c == 0 && i.d == 0,
                    4 => i.a <= 11 && i.b <= 5 && i.c == 0 && i.d == 0,
                    5 | 6 => i.a == 0,
                    7 => i.a <= 15 && (1..=7).contains(&i.b) && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn tip_input(g: &mut Source) -> TipInput {
    let kind = g.int(0u8..=7);
    match kind {
        0 | 1 => TipInput { kind, a: g.int(0u8..=15), b: 0, c: 0, d: 0 },
        2 => TipInput { kind, a: g.int(0u8..=7), b: g.int(0u8..=1), c: 0, d: 0 },
        3 => TipInput { kind, a: g.int(0u8..=9), b: g.int(0u8..=1), c: 0, d: 0 },
        4 => TipInput { kind, a: g.int(0u8..=11), b: g.int(0u8..=5), c: 0, d: 0 },
        7 => TipInput { kind, a: g.int(0u8..=15), b: g.int(1u8..=7), c: 0, d: 0 },
        _ => TipInput { kind, a: 0, b: g.int(0u8..=255), c: g.int(0u8..=255), d: g.int(0u8..=255) },
    }
}

fn gen_tip(g: &mut Source) -> TipCase {
    let mut inputs: Vec<TipInput> = Vec::new();
    match g.int(0u32..5) {
        0 => {
            // Mutation witness bundle (one tripwire per mutation).
            for (kind, a, b, c, d) in [(0u8, 0u8, 0u8, 0u8, 0u8), (0, 1, 0, 0, 0), (1, 0, 0, 0, 0), (0, 4, 0, 0, 0), (1, 2, 0, 0, 0), (0, 3, 0, 0, 0), (2, 0, 1, 0, 0), (2, 1, 1, 0, 0), (4, 0, 5, 0, 0)] {
                inputs.push(TipInput { kind, a, b, c, d });
            }
        }
        1 => {
            for (kind, a, b, c, d) in [(0u8, 2u8, 0u8, 0u8, 0u8), (1, 1, 0, 0, 0), (1, 2, 0, 0, 0), (2, 1, 1, 0, 0), (3, 0, 1, 0, 0), (4, 0, 5, 0, 0), (7, 1, 3, 0, 0), (5, 0, 7, 3, 9)] {
                inputs.push(TipInput { kind, a, b, c, d });
            }
        }
        2 => {
            inputs = vec![
                TipInput { kind: 0, a: 5, b: 0, c: 0, d: 0 },
                TipInput { kind: 1, a: 3, b: 0, c: 0, d: 0 },
                TipInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
                TipInput { kind: 3, a: 2, b: 0, c: 0, d: 0 },
                TipInput { kind: 4, a: 4, b: 5, c: 0, d: 0 },
                TipInput { kind: 6, a: 0, b: 11, c: 5, d: 2 },
                TipInput { kind: 7, a: 4, b: 2, c: 0, d: 0 },
                TipInput { kind: 7, a: 3, b: 1, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=TIP_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(tip_input(g));
            }
        }
        _ => {
            inputs.push(tip_input(g));
        }
    }
    inputs.truncate(TIP_MAX_INPUTS);
    TipCase { inputs }
}

fn shrink_tip(c: &TipCase, visitor: &mut dyn FnMut(TipCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: TipCase, visitor: &mut dyn FnMut(TipCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(TipCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 && old.kind != 7 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_tip(c: &TipCase, g: &mut Source) -> TipCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = tip_input(g);
    } else if m.inputs.len() < TIP_MAX_INPUTS {
        m.inputs.push(tip_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the telnet_iac_proto slice, shrinker/mutator attached.
pub fn tip_gen() -> impl ephyra::Gen<Value = TipCase> {
    gen_tip.with_shrink(shrink_tip).with_mutate(mutate_tip).boxed()
}

// ---------------------------------------------------------------------------
// pwdb_pwhash (A2-1285, ROCK-47): the /etc/passwd reader/updater and the
// XTEA password hash of apps/maux/pwdb.h and apps/maux/pwhash.h.
// ---------------------------------------------------------------------------

pub const PWP_MAX_OPS: usize = 16;
pub const PWP_MAX_FILE: usize = 3000;
pub const PWP_MAX_ARG: usize = 128;
pub const PWP_BUF_BYTES: usize = 2064;

/// One call into the pinned headers (each op is one line of the harness
/// script and one compared record). `cstr`-truncated inputs are passed
/// as they are: the C and the model both stop at the first NUL.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum PwdbOp {
    Load { file: Vec<u8> },
    Unlink,
    Lock { held: bool },
    NewDir { dir: bool },
    Ent { off: u32 },
    Find { name: Vec<u8> },
    Hash { pw: Vec<u8>, salt: Vec<u8> },
    Check { stored: Vec<u8>, pw: Vec<u8> },
    Set { name: Vec<u8>, field: Vec<u8> },
}

impl PwdbOp {
    pub fn size(&self) -> u64 {
        match self {
            PwdbOp::Load { file } => file.len() as u64 + 1,
            PwdbOp::Unlink => 1,
            PwdbOp::Lock { .. } | PwdbOp::NewDir { .. } => 1,
            PwdbOp::Ent { .. } => 2,
            PwdbOp::Find { name } => name.len() as u64 + 1,
            PwdbOp::Hash { pw, salt } => (pw.len() + salt.len()) as u64 + 1,
            PwdbOp::Check { stored, pw } => (stored.len() + pw.len()) as u64 + 1,
            PwdbOp::Set { name, field } => (name.len() + field.len()) as u64 + 1,
        }
    }
}

/// One pwdb_pwhash case: a short op script. The file, the name, the
/// field and the passwords stay inside the harness buffers.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PwdbCase {
    pub ops: Vec<PwdbOp>,
}

impl PwdbCase {
    pub fn new(ops: Vec<PwdbOp>) -> Self {
        PwdbCase { ops }
    }
    pub fn in_support(&self) -> bool {
        if self.ops.is_empty() || self.ops.len() > PWP_MAX_OPS {
            return false;
        }
        self.ops.iter().all(|op| match op {
            PwdbOp::Load { file } => file.len() <= PWP_MAX_FILE,
            PwdbOp::Unlink => true,
            PwdbOp::Lock { .. } | PwdbOp::NewDir { .. } => true,
            PwdbOp::Ent { off } => (*off as usize) < PWP_BUF_BYTES,
            PwdbOp::Find { name } => name.len() <= PWP_MAX_ARG,
            PwdbOp::Hash { pw, salt } => pw.len() <= PWP_MAX_ARG && salt.len() <= 8,
            PwdbOp::Check { stored, pw } => {
                stored.len() <= PWP_MAX_ARG && pw.len() <= PWP_MAX_ARG
            }
            PwdbOp::Set { name, field } => {
                name.len() <= PWP_MAX_ARG && field.len() <= PWP_MAX_ARG
            }
        })
    }
    pub fn size(&self) -> u64 {
        self.ops.iter().map(|o| o.size()).sum::<u64>() + 1
    }
}

fn pwp_name(g: &mut Source) -> Vec<u8> {
    let pool: [&[u8]; 12] = [
        b"root",
        b"apple",
        b"bin",
        b"nobody",
        b"",
        b"u",
        b"#",
        b"x\x00y",
        b"long-name-beyond-23-chars",
        b"a",
        b"root\x00",
        b"UPPER",
    ];
    pool[g.index(pool.len())].to_vec()
}

fn pwp_hash_field(g: &mut Source) -> Vec<u8> {
    match g.int(0u32..8) {
        0 => Vec::new(),
        1 => b"x".to_vec(),
        2 => b"*".to_vec(),
        3 => b"$short".to_vec(),
        4 => {
            let mut v = b"$".to_vec();
            v.extend(std::iter::repeat(b'a').take(*g.pick(&[14usize, 15, 16, 17])));
            v
        }
        5 => {
            let mut v = b"$".to_vec();
            for _ in 0..4 {
                v.push(*g.pick(&[b'a', b'A', b'9', b'.', b'/', b'z']));
            }
            for _ in 0..11 {
                v.push(*g.pick(&[b'a', b'B', b'7', b'+', b'_', b'Z']));
            }
            v
        }
        6 => {
            let n = *g.pick(&[0usize, 1, 16, 17, 31, 32, 33, 46, 47, 48, 63]);
            (0..n).map(|_| *g.pick(&[b'a', b'$', b'x', b'0'])).collect()
        }
        _ => {
            let n = *g.pick(&[8usize, 12, 16, 20, 24, 25, 26]);
            (0..n).map(|i| b'a' + (i % 26) as u8).collect()
        }
    }
}

fn pwp_pw(g: &mut Source) -> Vec<u8> {
    match g.int(0u32..6) {
        0 => Vec::new(),
        1 => {
            // every length up to 26, one block and two
            let n = g.int(0usize..=26);
            (0..n).map(|i| b'a' + (i % 26) as u8).collect()
        }
        2 => b"apple".to_vec(),
        3 => {
            let mut v = vec![b'q'; 30];
            v.truncate(*g.pick(&[11usize, 12, 13, 23, 24, 25]));
            v
        }
        4 => {
            let n = g.int(1usize..=24);
            (0..n)
                .map(|_| *g.pick(&[b'a', b'A', b'0', b'!', 0x80, b' ', b'\t']))
                .collect()
        }
        _ => b"p\x00ss".to_vec(),
    }
}

fn pwp_salt(g: &mut Source) -> Vec<u8> {
    match g.int(0u32..5) {
        0 => b"aP.1".to_vec(),
        1 => b"Zz09".to_vec(),
        2 => Vec::new(),
        3 => {
            let n = g.int(1usize..=4);
            (0..n).map(|_| *g.pick(&[b'a', b'/', b'9', b'Z'])).collect()
        }
        _ => {
            let n = *g.pick(&[4usize, 5, 8]);
            (0..n).map(|_| *g.pick(&[b'.', b'0', b'A', b'z', 0x80])).collect()
        }
    }
}

fn pwp_record(g: &mut Source) -> Vec<u8> {
    match g.int(0u32..14) {
        0 => b"root:$rT.0abcdefghijk:0:0:Super User:/root:/bin/msh\n".to_vec(),
        1 => b"apple::1000:100:Apple User:/home/apple:/bin/msh\n".to_vec(),
        2 => b"bin:*:1:1:System:/bin:/bin/false\n".to_vec(),
        3 => b"short:x:5\n".to_vec(),
        4 => b"last:x:7:7:L:/l:/bin/msh".to_vec(),
        5 => b"# comment with colons: a:b:c\n".to_vec(),
        6 => b"\n".to_vec(),
        7 => b"u:hash:12x:006:/d:/s\n".to_vec(),
        8 => b"v::4294967296:4294967295:/d:/s\n".to_vec(),
        9 => b"w::007:08:/d:/s\r\n".to_vec(),
        10 => {
            let mut v = b"n\x00ame:$x:1:2:L:/d:/s\n".to_vec();
            v.push(0x80);
            v
        }
        11 => b"a:b:1:2:3:4:5:6:7:8\n".to_vec(),
        12 => b"#no newline comment".to_vec(),
        _ => {
            // buckets of colons and truncation numbers
            let mut v = Vec::new();
            let c = *g.pick(&[0usize, 1, 5, 6, 7, 8, 9]);
            for i in 0..=c {
                if i > 0 {
                    v.push(b':');
                }
                let n = if i == 0 {
                    *g.pick(&[1usize, 23, 24, 25])
                } else if i == 5 {
                    *g.pick(&[0usize, 46, 47, 48, 49])
                } else if i == 6 {
                    *g.pick(&[0usize, 30, 31, 32, 33])
                } else {
                    *g.pick(&[0usize, 3, 17, 19, 20, 21])
                };
                for j in 0..n {
                    v.push(*g.pick(&[b'a' + (j % 5) as u8, b'0' + (j % 3) as u8, b'.', 0x80]));
                }
            }
            let term: [&[u8]; 3] = [b"\n", b"", b"\r\n"];
            v.extend_from_slice(term[g.index(term.len())]);
            v
        }
    }
}

fn pwp_big_file(n: usize) -> Vec<u8> {
    let mut f = b"u::1:1:G:/d:/s\n".to_vec();
    let need = n.saturating_sub(f.len());
    if need >= 2 {
        f.push(b'#');
        f.extend(std::iter::repeat(b'a').take(need - 2));
        f.push(b'\n');
    } else if need == 1 {
        f.push(b'\n');
    }
    f
}

fn pwp_file(g: &mut Source) -> Vec<u8> {
    match g.int(0u32..10) {
        0 => Vec::new(),
        1 => pwp_record(g),
        2 => pwp_big_file(*g.pick(&[1999usize, 2000, 2001, 2002, 2048, 2064])),
        3 => {
            let mut f = pwp_record(g);
            f.push(b'\n');
            f
        }
        4 => {
            let mut f = pwp_record(g);
            f.extend_from_slice(&pwp_record(g));
            f
        }
        _ => {
            let n = g.int(1usize..=4);
            let mut f = Vec::new();
            for _ in 0..n {
                f.extend_from_slice(&pwp_record(g));
            }
            if f.len() > PWP_MAX_FILE {
                f.truncate(PWP_MAX_FILE);
            }
            f
        }
    }
}

fn gen_pwp_op(g: &mut Source) -> PwdbOp {
    match g.int(0u32..13) {
        0 => PwdbOp::Load { file: pwp_file(g) },
        1 => PwdbOp::Unlink,
        2 => PwdbOp::Lock { held: g.bool() },
        3 => PwdbOp::NewDir { dir: g.bool() },
        4 | 5 => PwdbOp::Ent {
            off: *g.pick(&[0u32, 1, 2, 16, 17, 119, 1024, 1999, 2000, 2001, 2063]),
        },
        6 => PwdbOp::Ent { off: g.int(0u32..48) },
        7 => PwdbOp::Find { name: pwp_name(g) },
        8 => PwdbOp::Hash { pw: pwp_pw(g), salt: pwp_salt(g) },
        9 => PwdbOp::Check { stored: pwp_hash_field(g), pw: pwp_pw(g) },
        10 | 11 => PwdbOp::Set { name: pwp_name(g), field: pwp_hash_field(g) },
        _ => PwdbOp::Set {
            name: pwp_name(g),
            field: {
                // the 2032-byte edit bound: a long field on a big file
                let n = *g.pick(&[16usize, 31, 32, 33, 64]);
                (0..n).map(|i| b'a' + (i % 26) as u8).collect()
            },
        },
    }
}

fn gen_pwp(g: &mut Source) -> PwdbCase {
    let n = g.int(1usize..=PWP_MAX_OPS);
    let mut ops = Vec::with_capacity(n);
    ops.push(match g.int(0u32..4) {
        0 => PwdbOp::Unlink,
        1 | 2 => PwdbOp::Load { file: pwp_file(g) },
        _ => gen_pwp_op(g),
    });
    while ops.len() < n {
        ops.push(gen_pwp_op(g));
    }
    let mut c = PwdbCase { ops };
    if !c.in_support() {
        c = PwdbCase { ops: vec![PwdbOp::Load { file: pwp_file(g) }] };
    }
    c
}

fn shrink_pwp(c: &PwdbCase, visitor: &mut dyn FnMut(PwdbCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: PwdbCase,
                     visitor: &mut dyn FnMut(PwdbCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.in_support() && cand.size() < c.size() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    try_visit(PwdbCase { ops: Vec::new() }, visitor)?;
    if c.ops.len() > 1 {
        try_visit(PwdbCase { ops: c.ops[..c.ops.len() / 2].to_vec() }, visitor)?;
        try_visit(PwdbCase { ops: c.ops[c.ops.len() / 2..].to_vec() }, visitor)?;
    }
    for i in 0..c.ops.len() {
        let mut ops = c.ops.clone();
        ops.remove(i);
        try_visit(PwdbCase { ops }, visitor)?;
    }
    for i in 0..c.ops.len() {
        for shorter in shrink_pwp_op(&c.ops[i]) {
            let mut ops = c.ops.clone();
            ops[i] = shorter;
            try_visit(PwdbCase { ops }, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn shrink_pwp_op(op: &PwdbOp) -> Vec<PwdbOp> {
    let mut out = Vec::new();
    match op {
        PwdbOp::Load { file } if !file.is_empty() => {
            out.push(PwdbOp::Load { file: Vec::new() });
            if file.len() > 1 {
                out.push(PwdbOp::Load { file: file[..file.len() / 2].to_vec() });
                out.push(PwdbOp::Load { file: file[file.len() / 2..].to_vec() });
            }
        }
        PwdbOp::Ent { off } if *off > 0 => {
            out.push(PwdbOp::Ent { off: off / 2 });
            out.push(PwdbOp::Ent { off: off - 1 });
        }
        PwdbOp::Find { name } if name.len() > 1 => {
            out.push(PwdbOp::Find { name: name[..name.len() - 1].to_vec() });
            out.push(PwdbOp::Find { name: name[..name.len() / 2].to_vec() });
        }
        PwdbOp::Hash { pw, salt } => {
            if pw.len() > 1 {
                out.push(PwdbOp::Hash { pw: pw[..pw.len() / 2].to_vec(), salt: salt.clone() });
            } else if !pw.is_empty() {
                out.push(PwdbOp::Hash { pw: Vec::new(), salt: salt.clone() });
            }
            if !salt.is_empty() {
                out.push(PwdbOp::Hash { pw: pw.clone(), salt: salt[..salt.len() - 1].to_vec() });
            }
        }
        PwdbOp::Check { stored, pw } => {
            if stored.len() > 1 {
                out.push(PwdbOp::Check { stored: stored[..stored.len() / 2].to_vec(), pw: pw.clone() });
            }
            if !stored.is_empty() {
                out.push(PwdbOp::Check { stored: Vec::new(), pw: pw.clone() });
            }
            if pw.len() > 1 {
                out.push(PwdbOp::Check { stored: stored.clone(), pw: pw[..pw.len() / 2].to_vec() });
            }
        }
        PwdbOp::Set { name, field } => {
            if !name.is_empty() {
                out.push(PwdbOp::Set { name: Vec::new(), field: field.clone() });
            }
            if !field.is_empty() {
                out.push(PwdbOp::Set { name: name.clone(), field: Vec::new() });
            }
            if field.len() > 1 {
                out.push(PwdbOp::Set { name: name.clone(), field: field[..field.len() / 2].to_vec() });
            }
        }
        _ => {}
    }
    out
}

fn mutate_pwp(c: &PwdbCase, g: &mut Source) -> PwdbCase {
    let mut m = c.clone();
    if m.ops.is_empty() {
        m.ops.push(gen_pwp_op(g));
    } else if m.ops.len() >= PWP_MAX_OPS || g.bool() {
        let i = g.int(0usize..m.ops.len());
        m.ops[i] = gen_pwp_op(g);
    } else {
        let i = g.int(0usize..=m.ops.len());
        let op = gen_pwp_op(g);
        m.ops.insert(i, op);
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the pwdb_pwhash slice, shrinker/mutator attached.
pub fn pwdb_gen() -> impl ephyra::Gen<Value = PwdbCase> {
    gen_pwp.with_shrink(shrink_pwp).with_mutate(mutate_pwp).boxed()
}

// ---- spflash_core slice (A2-1300, ROCK-51) ----

/// Upper bound on cases per `SpfCase` (witness bundle needs 12 scenarios).
pub const SPF_MAX_INPUTS: usize = 12;

/// One spflash_core scenario. `kind` selects:
///   0 crc (a len 0..=20, b seed)  1 build/parse (a kind-idx, b seq-idx,
///   c len-idx, d corrupt)  2 guard (a target-idx, b root-idx)
///   3 match volume (a vol-idx, b name1-idx, c name2-idx)
///   4 start (a unit-idx, b root-idx, c flags-idx, d blocks-idx;
///   fblk/writable/unit_blocks fixed by a sub-table in the slice)
///   5 chunk session (a blocks-idx, b mode)  6 full-data session (a mode)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SpfInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SpfCase {
    pub inputs: Vec<SpfInput>,
}

impl SpfCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= SPF_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0 => i.a <= 20 && i.c == 0 && i.d == 0,
                    1 => i.a <= 3 && i.b <= 3 && i.c <= 4 && i.d <= 4,
                    2 => i.a <= 9 && i.b <= 9 && i.c == 0 && i.d == 0,
                    3 => i.a <= 7 && i.b <= 7 && i.c <= 7 && i.d == 0,
                    4 => i.a <= 9 && i.b <= 9 && i.c <= 4 && i.d <= 5,
                    5 => i.a <= 2 && i.b <= 3 && i.c == 0 && i.d == 0,
                    6 => i.a <= 3 && i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn spf_input(g: &mut Source) -> SpfInput {
    let kind = g.int(0u8..=6);
    match kind {
        0 => SpfInput { kind, a: g.int(0u8..=20), b: g.int(0u8..=255), c: 0, d: 0 },
        1 => SpfInput { kind, a: g.int(0u8..=3), b: g.int(0u8..=3), c: g.int(0u8..=4), d: g.int(0u8..=4) },
        2 => SpfInput { kind, a: g.int(0u8..=9), b: g.int(0u8..=9), c: 0, d: 0 },
        3 => SpfInput { kind, a: g.int(0u8..=7), b: g.int(0u8..=7), c: g.int(0u8..=7), d: 0 },
        4 => SpfInput { kind, a: g.int(0u8..=9), b: g.int(0u8..=9), c: g.int(0u8..=4), d: g.int(0u8..=5) },
        5 => SpfInput { kind, a: g.int(0u8..=2), b: g.int(0u8..=3), c: 0, d: 0 },
        _ => SpfInput { kind, a: g.int(0u8..=3), b: 0, c: 0, d: 0 },
    }
}

fn spf_witness_inputs() -> Vec<SpfInput> {
    // One tripwire per mutation family (see spflash_core::SPF_MUTATIONS).
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 0, 0, 0, 0),
        (0, 1, 0, 0, 0),
        (0, 2, 0, 0, 0),
        (0, 5, 1, 0, 0),
        (1, 1, 0, 1, 0),
        (1, 1, 0, 0, 0),
        (1, 2, 0, 2, 0),
        (1, 2, 0, 3, 0),
        (2, 0, 0, 0, 0),
        (2, 3, 1, 0, 0),
        (3, 0, 0, 0, 0),
        (0, 3, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| SpfInput { kind, a, b, c, d }).collect()
}

fn gen_spf(g: &mut Source) -> SpfCase {
    let mut inputs: Vec<SpfInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = spf_witness_inputs(),
        1 => {
            for (kind, a, b, c, d) in [(0u8, 1u8, 9u8, 0u8, 0u8), (1, 0, 0, 0, 0), (2, 3, 1, 0, 0), (3, 2, 2, 0, 0), (4, 2, 1, 0, 1), (5, 0, 0, 0, 0), (5, 2, 2, 0, 0), (6, 1, 0, 0, 0)] {
                inputs.push(SpfInput { kind, a, b, c, d });
            }
        }
        2 => {
            inputs = vec![
                SpfInput { kind: 0, a: 20, b: 255, c: 0, d: 0 },
                SpfInput { kind: 1, a: 3, b: 3, c: 4, d: 4 },
                SpfInput { kind: 2, a: 0, b: 9, c: 0, d: 0 },
                SpfInput { kind: 3, a: 0, b: 1, c: 1, d: 0 },
                SpfInput { kind: 4, a: 0, b: 1, c: 1, d: 0 },
                SpfInput { kind: 5, a: 2, b: 3, c: 0, d: 0 },
                SpfInput { kind: 6, a: 3, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=SPF_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(spf_input(g));
            }
        }
        _ => inputs.push(spf_input(g)),
    }
    inputs.truncate(SPF_MAX_INPUTS);
    SpfCase { inputs }
}

fn shrink_spf(c: &SpfCase, visitor: &mut dyn FnMut(SpfCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: SpfCase, visitor: &mut dyn FnMut(SpfCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(SpfCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_spf(c: &SpfCase, g: &mut Source) -> SpfCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = spf_input(g);
    } else if m.inputs.len() < SPF_MAX_INPUTS {
        m.inputs.push(spf_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the spflash_core slice, shrinker/mutator attached.
pub fn spf_gen() -> impl ephyra::Gen<Value = SpfCase> {
    gen_spf.with_shrink(shrink_spf).with_mutate(mutate_spf).boxed()
}

// ---- inetd_telnet_text slice (A2-1302, ROCK-52) ----

/// Upper bound on cases per `IttCase` (witness bundle needs 12 scenarios).
pub const ITT_MAX_INPUTS: usize = 12;

/// One inetd_telnet_text scenario. `kind` selects:
///   0 untext (a pattern-idx, b last_cr)
///   1 escape (a pattern-idx, b last_cr, c mode: 0 raw pipeline,
///     1 telnet pipeline, 2 direct td_escape telnet, 3 direct raw)
///   2 is_telnet gate (a port-idx, b prog-idx)
///   3 inetd.conf contract (a variant-idx)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct IttInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct IttCase {
    pub inputs: Vec<IttInput>,
}

impl IttCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= ITT_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0 => i.a <= 7 && i.b <= 1 && i.c == 0 && i.d == 0,
                    1 => i.a <= 7 && i.b <= 1 && i.c <= 3 && i.d == 0,
                    2 => i.a <= 4 && i.b <= 5 && i.c == 0 && i.d == 0,
                    3 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn itt_input(g: &mut Source) -> IttInput {
    let kind = g.int(0u8..=3);
    match kind {
        0 => IttInput { kind, a: g.int(0u8..=7), b: g.int(0u8..=1), c: 0, d: 0 },
        1 => IttInput { kind, a: g.int(0u8..=7), b: g.int(0u8..=1), c: g.int(0u8..=3), d: 0 },
        2 => IttInput { kind, a: g.int(0u8..=4), b: g.int(0u8..=5), c: 0, d: 0 },
        _ => IttInput { kind, a: g.int(0u8..=7), b: 0, c: 0, d: 0 },
    }
}

fn itt_witness_inputs() -> Vec<IttInput> {
    // One tripwire per mutation family (see inetd_telnet_text::ITT_MUTATIONS).
    let raw: [(u8, u8, u8, u8, u8); 12] = [
        (0, 0, 0, 0, 0),
        (0, 1, 0, 0, 0),
        (0, 2, 0, 0, 0),
        (0, 5, 1, 0, 0),
        (1, 1, 0, 1, 0),
        (1, 1, 0, 0, 0),
        (1, 2, 0, 1, 0),
        (1, 2, 0, 2, 0),
        (1, 2, 0, 3, 0),
        (2, 0, 0, 0, 0),
        (3, 0, 0, 0, 0),
        (0, 3, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| IttInput { kind, a, b, c, d }).collect()
}

fn gen_itt(g: &mut Source) -> IttCase {
    let mut inputs: Vec<IttInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = itt_witness_inputs(),
        1 => {
            for (kind, a, b, c, d) in [(0u8, 1u8, 0u8, 0u8, 0u8), (1, 4, 1, 1, 0), (1, 5, 0, 2, 0), (2, 4, 4, 0, 0), (3, 6, 0, 0, 0), (0, 7, 1, 0, 0)] {
                inputs.push(IttInput { kind, a, b, c, d });
            }
        }
        2 => {
            inputs = vec![
                IttInput { kind: 0, a: 7, b: 1, c: 0, d: 0 },
                IttInput { kind: 1, a: 0, b: 0, c: 3, d: 0 },
                IttInput { kind: 1, a: 6, b: 1, c: 1, d: 0 },
                IttInput { kind: 2, a: 3, b: 5, c: 0, d: 0 },
                IttInput { kind: 3, a: 5, b: 0, c: 0, d: 0 },
                IttInput { kind: 3, a: 1, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=ITT_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(itt_input(g));
            }
        }
        _ => inputs.push(itt_input(g)),
    }
    inputs.truncate(ITT_MAX_INPUTS);
    IttCase { inputs }
}

fn shrink_itt(c: &IttCase, visitor: &mut dyn FnMut(IttCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: IttCase, visitor: &mut dyn FnMut(IttCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(IttCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_itt(c: &IttCase, g: &mut Source) -> IttCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = itt_input(g);
    } else if m.inputs.len() < ITT_MAX_INPUTS {
        m.inputs.push(itt_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the inetd_telnet_text slice, shrinker/mutator attached.
pub fn itt_gen() -> impl ephyra::Gen<Value = IttCase> {
    gen_itt.with_shrink(shrink_itt).with_mutate(mutate_itt).boxed()
}

// ---- bye_unit_handoff slice (A2-1306, ROCK-54) ----

/// Upper bound on cases per `BuhCase` (witness bundle needs 14 scenarios).
pub const BUH_MAX_INPUTS: usize = 14;

/// One bye_unit_handoff scenario. `kind` selects:
///   0 bye CLI (a argv-variant-idx 0..=17)
///   1 PRC_BYE_UNIT gate (a unit-idx into GATE_UNITS)
///   2 stage1 handoff consume (a handoff-variant-idx 0..=5)
///   3 chain writer (a unit-1 0..=7, b read-ok)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BuhInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BuhCase {
    pub inputs: Vec<BuhInput>,
}

impl BuhCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= BUH_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0 => i.a <= 17 && i.b == 0 && i.c == 0 && i.d == 0,
                    1 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    2 => i.a <= 5 && i.b == 0 && i.c == 0 && i.d == 0,
                    3 => i.a <= 7 && i.b <= 1 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn buh_input(g: &mut Source) -> BuhInput {
    let kind = g.int(0u8..=3);
    match kind {
        0 => BuhInput { kind, a: g.int(0u8..=17), b: 0, c: 0, d: 0 },
        1 => BuhInput { kind, a: g.int(0u8..=7), b: 0, c: 0, d: 0 },
        2 => BuhInput { kind, a: g.int(0u8..=5), b: 0, c: 0, d: 0 },
        _ => BuhInput { kind, a: g.int(0u8..=7), b: g.int(0u8..=1), c: 0, d: 0 },
    }
}

fn buh_witness_inputs() -> Vec<BuhInput> {
    // One tripwire per mutation family (see bye_unit_handoff::BUH_MUTATIONS).
    let raw: [(u8, u8, u8, u8, u8); 14] = [
        (0, 1, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (0, 6, 0, 0, 0),
        (0, 9, 0, 0, 0),
        (0, 0, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (1, 3, 0, 0, 0),
        (1, 1, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 1, 0, 0, 0),
        (2, 2, 0, 0, 0),
        (3, 2, 0, 0, 0),
        (3, 2, 1, 0, 0),
        (0, 14, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| BuhInput { kind, a, b, c, d }).collect()
}

fn gen_buh(g: &mut Source) -> BuhCase {
    let mut inputs: Vec<BuhInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = buh_witness_inputs(),
        1 => {
            for (kind, a, b, c, d) in [(0u8, 2u8, 0u8, 0u8, 0u8), (0, 17, 0, 0, 0), (1, 4, 0, 0, 0), (2, 5, 0, 0, 0), (3, 7, 1, 0, 0), (3, 0, 0, 0, 0)] {
                inputs.push(BuhInput { kind, a, b, c, d });
            }
        }
        2 => {
            inputs = vec![
                BuhInput { kind: 0, a: 11, b: 0, c: 0, d: 0 },
                BuhInput { kind: 0, a: 7, b: 0, c: 0, d: 0 },
                BuhInput { kind: 0, a: 13, b: 0, c: 0, d: 0 },
                BuhInput { kind: 1, a: 2, b: 0, c: 0, d: 0 },
                BuhInput { kind: 2, a: 3, b: 0, c: 0, d: 0 },
                BuhInput { kind: 2, a: 4, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=BUH_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(buh_input(g));
            }
        }
        _ => inputs.push(buh_input(g)),
    }
    inputs.truncate(BUH_MAX_INPUTS);
    BuhCase { inputs }
}

fn shrink_buh(c: &BuhCase, visitor: &mut dyn FnMut(BuhCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: BuhCase, visitor: &mut dyn FnMut(BuhCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(BuhCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_buh(c: &BuhCase, g: &mut Source) -> BuhCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = buh_input(g);
    } else if m.inputs.len() < BUH_MAX_INPUTS {
        m.inputs.push(buh_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the bye_unit_handoff slice, shrinker/mutator attached.
pub fn buh_gen() -> impl ephyra::Gen<Value = BuhCase> {
    gen_buh.with_shrink(shrink_buh).with_mutate(mutate_buh).boxed()
}

// ---- idle_t1_rearm slice (A2-1309, ROCK-55) ----

/// Upper bound on cases per `ItrCase` (witness bundle needs 13 scenarios).
pub const ITR_MAX_INPUTS: usize = 13;

/// One idle_t1_rearm scenario. `kind` selects:
///   0 IRQ bus step (a bus-variant-idx 0..=7)
///   1 IDLE_PROC check (a idle-variant-idx 0..=7)
///   2 full recovery (a recover-variant-idx 0..=7)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ItrInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ItrCase {
    pub inputs: Vec<ItrInput>,
}

impl ItrCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= ITR_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0..=2 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn itr_input(g: &mut Source) -> ItrInput {
    let kind = g.int(0u8..=2);
    ItrInput { kind, a: g.int(0u8..=7), b: 0, c: 0, d: 0 }
}

fn itr_witness_inputs() -> Vec<ItrInput> {
    let raw: [(u8, u8, u8, u8, u8); 13] = [
        (0, 1, 0, 0, 0),
        (0, 0, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (0, 2, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (1, 1, 0, 0, 0),
        (1, 3, 0, 0, 0),
        (1, 6, 0, 0, 0),
        (1, 2, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 1, 0, 0, 0),
        (2, 2, 0, 0, 0),
        (2, 3, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| ItrInput { kind, a, b, c, d }).collect()
}

fn gen_itr(g: &mut Source) -> ItrCase {
    let mut inputs: Vec<ItrInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = itr_witness_inputs(),
        1 => {
            for (kind, a) in [(0u8, 3u8), (0, 5), (1, 5), (1, 7), (2, 4), (2, 7)] {
                inputs.push(ItrInput { kind, a, b: 0, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                ItrInput { kind: 0, a: 6, b: 0, c: 0, d: 0 },
                ItrInput { kind: 0, a: 7, b: 0, c: 0, d: 0 },
                ItrInput { kind: 1, a: 4, b: 0, c: 0, d: 0 },
                ItrInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
                ItrInput { kind: 2, a: 5, b: 0, c: 0, d: 0 },
                ItrInput { kind: 2, a: 6, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=ITR_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(itr_input(g));
            }
        }
        _ => inputs.push(itr_input(g)),
    }
    inputs.truncate(ITR_MAX_INPUTS);
    ItrCase { inputs }
}

fn shrink_itr(c: &ItrCase, visitor: &mut dyn FnMut(ItrCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: ItrCase, visitor: &mut dyn FnMut(ItrCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(ItrCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_itr(c: &ItrCase, g: &mut Source) -> ItrCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = itr_input(g);
    } else if m.inputs.len() < ITR_MAX_INPUTS {
        m.inputs.push(itr_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the idle_t1_rearm slice, shrinker/mutator attached.
pub fn itr_gen() -> impl ephyra::Gen<Value = ItrCase> {
    gen_itr.with_shrink(shrink_itr).with_mutate(mutate_itr).boxed()
}

// ---- a2bench_boot slice (A2-1305, ROCK-52) ----

/// Upper bound on cases per `BbCase` (the witness bundle needs 17).
pub const BB_MAX_INPUTS: usize = 20;

/// One a2bench_boot scenario. `kind` selects:
///   0 boot request (a unit 0..=255, b signature mode 0..=3, c read mode
///     0..=1, d repeat 0..=2)
///   1 console burst (a burst pool index 0..=14, b reset sfill 0..=1)
///   2 con_cmd line (a line pool index 0..=8)
///   3 ssc_init registers (a == 0)
///   4 guest `sp_call` run (a unit 1..=8, b sig mode 0..=3, c read mode
///     0..=1, d zero-page fill seed)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BbInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BbCase {
    pub inputs: Vec<BbInput>,
}

impl BbCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= BB_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.b <= 3 && i.c <= 1 && i.d <= 2,
                1 => i.a <= 14 && i.b <= 1 && i.c == 0 && i.d == 0,
                2 => i.a <= 8 && i.b == 0 && i.c == 0 && i.d == 0,
                3 => i.a == 0 && i.b == 0 && i.c == 0 && i.d == 0,
                4 => (1..=8).contains(&i.a) && i.b <= 3 && i.c <= 1,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn bb_input(g: &mut Source) -> BbInput {
    let kind = g.int(0u8..=4);
    match kind {
        0 => BbInput { kind, a: g.int(0u8..=255), b: g.int(0u8..=3), c: g.int(0u8..=1), d: g.int(0u8..=2) },
        1 => BbInput { kind, a: g.int(0u8..=14), b: g.int(0u8..=1), c: 0, d: 0 },
        2 => BbInput { kind, a: g.int(0u8..=8), b: 0, c: 0, d: 0 },
        3 => BbInput { kind, a: 0, b: 0, c: 0, d: 0 },
        _ => BbInput { kind, a: g.int(1u8..=8), b: g.int(0u8..=3), c: g.int(0u8..=1), d: g.int(0u8..=255) },
    }
}

fn bb_witness_inputs() -> Vec<BbInput> {
    // One tripwire per mutation family (see a2bench_boot::BB_MUTATIONS).
    let raw: [(u8, u8, u8, u8, u8); 11] = [
        (4, 2, 0, 0, 0x11), // guest: good boot (sig, zp, dispatch, handoff)
        (4, 1, 1, 0, 0x22), // guest: bad first signature
        (4, 3, 0, 1, 0x33), // guest: card read error
        (0, 0, 0, 0, 0),    // unit 0 refused
        (0, 9, 0, 0, 0),    // unit 9 refused
        (0, 3, 3, 0, 0),    // no SmartPort -> BE_NOSMART
        (0, 3, 0, 0, 1),    // repeat answered from cache
        (0, 5, 0, 0, 0),    // a good boot and its ACK order
        (3, 0, 0, 0, 0),    // ssc_init $01/$1E
        (1, 14, 1, 0, 0),   // "boot\x002" injection tripwire
        (1, 8, 1, 0, 0),    // "A2"+NUL burst: frame path
    ];
    let mut inputs: Vec<BbInput> = raw
        .iter()
        .map(|&(kind, a, b, c, d)| BbInput { kind, a, b, c, d })
        .collect();
    // lone 'A' / '2' / CR: the trailing-'A' defer tripwire
    inputs.push(BbInput { kind: 1, a: 10, b: 1, c: 0, d: 0 });
    inputs.push(BbInput { kind: 1, a: 11, b: 0, c: 0, d: 0 });
    inputs.push(BbInput { kind: 1, a: 13, b: 0, c: 0, d: 0 });
    inputs
}

/// A guest run is an `a2emu65` child; keep the campaign bounded.
fn cap_guest_inputs(inputs: &mut [BbInput], max: usize) {
    let mut n = 0;
    for i in inputs.iter_mut() {
        if i.kind == 4 {
            n += 1;
            if n > max {
                *i = BbInput { kind: 0, a: 1, b: 0, c: 0, d: 0 };
            }
        }
    }
}

fn gen_bb(g: &mut Source) -> BbCase {
    let mut inputs: Vec<BbInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = bb_witness_inputs(),
        1 => {
            for (kind, a, b, c, d) in [
                (0u8, 1u8, 0u8, 0u8, 1u8),
                (0, 8, 0, 0, 0),
                (0, 9, 0, 0, 2),
                (0, 2, 3, 0, 0),
                (0, 4, 0, 1, 0),
                (2, 0, 0, 0, 0),
                (1, 0, 1, 0, 0),
                (1, 9, 1, 0, 0),
                (4, 1, 0, 0, 7),
            ] {
                inputs.push(BbInput { kind, a, b, c, d });
            }
        }
        2 => {
            inputs = vec![
                BbInput { kind: 1, a: 8, b: 1, c: 0, d: 0 },
                BbInput { kind: 1, a: 7, b: 0, c: 0, d: 0 },
                BbInput { kind: 1, a: 10, b: 1, c: 0, d: 0 },
                BbInput { kind: 1, a: 11, b: 0, c: 0, d: 0 },
                BbInput { kind: 1, a: 13, b: 0, c: 0, d: 0 },
                BbInput { kind: 2, a: 5, b: 0, c: 0, d: 0 },
                BbInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=8);
            for _ in 0..n {
                inputs.push(bb_input(g));
            }
        }
        _ => inputs.push(bb_input(g)),
    }
    inputs.truncate(BB_MAX_INPUTS);
    cap_guest_inputs(&mut inputs, 3);
    BbCase { inputs }
}

fn shrink_bb(c: &BbCase, visitor: &mut dyn FnMut(BbCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: BbCase, visitor: &mut dyn FnMut(BbCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(BbCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_bb(c: &BbCase, g: &mut Source) -> BbCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = bb_input(g);
    } else if m.inputs.len() < BB_MAX_INPUTS {
        m.inputs.push(bb_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2bench_boot slice, shrinker/mutator attached.
pub fn bb_gen() -> impl ephyra::Gen<Value = BbCase> {
    gen_bb.with_shrink(shrink_bb).with_mutate(mutate_bb).boxed()
}

// ---- bye_root_handoff slice (A2-1313, ROCK-57) ----

/// Upper bound on cases per `BrhCase` (witness bundle needs 12 scenarios).
pub const BRH_MAX_INPUTS: usize = 12;

/// One bye_root_handoff scenario. `kind` selects:
///   0 stage1/BI_UNIT propagation (a prop-variant-idx 0..=7)
///   1 stage2 read unit (a = sel-1, 0..=7)
///   2 bye CLI -> root end-to-end (a cli-code 0..=7)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BrhInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BrhCase {
    pub inputs: Vec<BrhInput>,
}

impl BrhCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= BRH_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0..=2 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn brh_input(g: &mut Source) -> BrhInput {
    let kind = g.int(0u8..=2);
    BrhInput { kind, a: g.int(0u8..=7), b: 0, c: 0, d: 0 }
}

fn brh_witness_inputs() -> Vec<BrhInput> {
    let raw: [(u8, u8, u8, u8, u8); 12] = [
        (0, 0, 0, 0, 0),
        (1, 4, 0, 0, 0),
        (2, 3, 0, 0, 0),
        (0, 2, 0, 0, 0),
        (0, 5, 0, 0, 0),
        (0, 3, 0, 0, 0),
        (2, 4, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 1, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (2, 7, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| BrhInput { kind, a, b, c, d }).collect()
}

fn gen_brh(g: &mut Source) -> BrhCase {
    let mut inputs: Vec<BrhInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = brh_witness_inputs(),
        1 => {
            for (kind, a) in [(0u8, 1u8), (0, 6), (0, 7), (1, 3), (1, 7), (2, 2)] {
                inputs.push(BrhInput { kind, a, b: 0, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                BrhInput { kind: 0, a: 6, b: 0, c: 0, d: 0 },
                BrhInput { kind: 1, a: 1, b: 0, c: 0, d: 0 },
                BrhInput { kind: 1, a: 5, b: 0, c: 0, d: 0 },
                BrhInput { kind: 2, a: 5, b: 0, c: 0, d: 0 },
                BrhInput { kind: 2, a: 6, b: 0, c: 0, d: 0 },
                BrhInput { kind: 2, a: 2, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=BRH_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(brh_input(g));
            }
        }
        _ => inputs.push(brh_input(g)),
    }
    inputs.truncate(BRH_MAX_INPUTS);
    BrhCase { inputs }
}

fn shrink_brh(c: &BrhCase, visitor: &mut dyn FnMut(BrhCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: BrhCase, visitor: &mut dyn FnMut(BrhCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(BrhCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_brh(c: &BrhCase, g: &mut Source) -> BrhCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = brh_input(g);
    } else if m.inputs.len() < BRH_MAX_INPUTS {
        m.inputs.push(brh_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the bye_root_handoff slice, shrinker/mutator attached.
pub fn brh_gen() -> impl ephyra::Gen<Value = BrhCase> {
    gen_brh.with_shrink(shrink_brh).with_mutate(mutate_brh).boxed()
}

// ---- ssc_hold_tx_dirty slice (A2-1316, ROCK-58) ----

/// Upper bound on cases per `ShtCase` (witness bundle needs 12 scenarios).
pub const SHT_MAX_INPUTS: usize = 12;

/// One ssc_hold_tx_dirty scenario. `kind` selects:
///   0 SER_HOLD (a hold-variant-idx 0..=7)
///   1 SER_TXBYTE/TXWAIT lifecycle (a tx-variant-idx 0..=7)
///   2 SER_GATE net gate (a gate-variant-idx 0..=7)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ShtInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ShtCase {
    pub inputs: Vec<ShtInput>,
}

impl ShtCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= SHT_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0..=2 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn sht_input(g: &mut Source) -> ShtInput {
    let kind = g.int(0u8..=2);
    ShtInput { kind, a: g.int(0u8..=7), b: 0, c: 0, d: 0 }
}

fn sht_witness_inputs() -> Vec<ShtInput> {
    let raw: [(u8, u8, u8, u8, u8); 12] = [
        (0, 0, 0, 0, 0),
        (0, 1, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (1, 2, 0, 0, 0),
        (1, 3, 0, 0, 0),
        (0, 3, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 3, 0, 0, 0),
        (0, 6, 0, 0, 0),
        (1, 4, 0, 0, 0),
        (2, 5, 0, 0, 0),
        (0, 4, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| ShtInput { kind, a, b, c, d }).collect()
}

fn gen_sht(g: &mut Source) -> ShtCase {
    let mut inputs: Vec<ShtInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = sht_witness_inputs(),
        1 => {
            for (kind, a) in [(0u8, 5u8), (0, 7), (1, 1), (1, 6), (2, 2), (2, 6)] {
                inputs.push(ShtInput { kind, a, b: 0, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                ShtInput { kind: 0, a: 6, b: 0, c: 0, d: 0 },
                ShtInput { kind: 1, a: 5, b: 0, c: 0, d: 0 },
                ShtInput { kind: 1, a: 7, b: 0, c: 0, d: 0 },
                ShtInput { kind: 2, a: 1, b: 0, c: 0, d: 0 },
                ShtInput { kind: 2, a: 7, b: 0, c: 0, d: 0 },
                ShtInput { kind: 0, a: 2, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=SHT_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(sht_input(g));
            }
        }
        _ => inputs.push(sht_input(g)),
    }
    inputs.truncate(SHT_MAX_INPUTS);
    ShtCase { inputs }
}

fn shrink_sht(c: &ShtCase, visitor: &mut dyn FnMut(ShtCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: ShtCase, visitor: &mut dyn FnMut(ShtCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(ShtCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_sht(c: &ShtCase, g: &mut Source) -> ShtCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = sht_input(g);
    } else if m.inputs.len() < SHT_MAX_INPUTS {
        m.inputs.push(sht_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the ssc_hold_tx_dirty slice, shrinker/mutator attached.
pub fn sht_gen() -> impl ephyra::Gen<Value = ShtCase> {
    gen_sht.with_shrink(shrink_sht).with_mutate(mutate_sht).boxed()
}

// ---- a2benchctl_wire slice (A2-1310, ROCK-56) ----

/// Upper bound on inputs per `AbwCase` (the witness bundle needs 23).
pub const ABW_MAX_INPUTS: usize = 32;

/// One `a2benchctl_wire` scenario. `kind` selects the driver op:
///   0 crc     (a data length 0..=16, b seed)
///   1 build   (a ptype index 0..=4, b seq hi, c seq lo / body length, d seed)
///   2 parse   (a frame case 0..=8)
///   3 stream  (a chunk plan 0..=8)
///   4 boot    (a unit 0..=255, b reply 0..=9, c lost attempts 0..=6)
///   5 sscmode CLI (a mode index 0..=4)
///   6 sscmode direct (a mode byte 0..=2)
///   7 serial  (a baud index 0..=2)
///   8 text    (a data case 0..=4)
///   9 boot with a text unit argument (a pool index 0..=5, b reply, c lost)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AbwInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AbwCase {
    pub inputs: Vec<AbwInput>,
}

impl AbwCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= ABW_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.a <= 16 && i.c == 0 && i.d == 0,
                1 => i.a <= 4 && i.c <= 16,
                2 => i.a <= 8 && i.b == 0 && i.c == 0 && i.d == 0,
                3 => i.a <= 8 && i.b == 0 && i.c == 0 && i.d == 0,
                4 => i.b <= 9 && i.c <= 6 && i.d == 0,
                5 => i.a <= 4 && i.b == 0 && i.c == 0 && i.d == 0,
                6 => i.a <= 2 && i.b == 0 && i.c == 0 && i.d == 0,
                7 => i.a <= 2 && i.b == 0 && i.c == 0 && i.d == 0,
                8 => i.a <= 4 && i.b == 0 && i.c == 0 && i.d == 0,
                9 => i.a <= 5 && i.b <= 9 && i.c <= 6 && i.d == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn abw_input(g: &mut Source) -> AbwInput {
    let kind = g.int(0u8..=9);
    match kind {
        0 => AbwInput { kind, a: g.int(0u8..=16), b: g.int(0u8..=255), c: 0, d: 0 },
        1 => AbwInput { kind, a: g.int(0u8..=4), b: g.int(0u8..=255), c: g.int(0u8..=16), d: g.int(0u8..=255) },
        2 => AbwInput { kind, a: g.int(0u8..=8), b: 0, c: 0, d: 0 },
        3 => AbwInput { kind, a: g.int(0u8..=8), b: 0, c: 0, d: 0 },
        4 => AbwInput { kind, a: g.int(0u8..=255), b: g.int(0u8..=9), c: g.int(0u8..=6), d: 0 },
        5 => AbwInput { kind, a: g.int(0u8..=4), b: 0, c: 0, d: 0 },
        6 => AbwInput { kind, a: g.int(0u8..=2), b: 0, c: 0, d: 0 },
        7 => AbwInput { kind, a: g.int(0u8..=2), b: 0, c: 0, d: 0 },
        8 => AbwInput { kind, a: g.int(0u8..=4), b: 0, c: 0, d: 0 },
        _ => AbwInput { kind, a: g.int(0u8..=5), b: g.int(0u8..=9), c: g.int(0u8..=6), d: 0 },
    }
}

/// One tripwire per mutation family (see `a2benchctl_wire::ABW_MUTATIONS`).
pub fn abw_witness_inputs() -> Vec<AbwInput> {
    let raw: [(u8, u8, u8, u8, u8); 23] = [
        (0, 9, 0x5A, 0, 0),    // crc pattern
        (1, 2, 0x12, 5, 0x77), // build: BC_BOOT $30, body bytes
        (2, 1, 0, 0, 0),       // parse: short
        (2, 2, 0, 0, 0),       // parse: bad magic
        (2, 3, 0, 0, 0),       // parse: bad length
        (2, 4, 0, 0, 0),       // parse: bad crc
        (3, 3, 0, 0, 0),       // stream: oversized length kept/dropped
        (4, 0, 1, 0, 0),       // boot: unit 0 refused
        (4, 9, 1, 0, 0),       // boot: unit 9 refused
        (4, 3, 2, 0, 0),       // boot: ACK body mismatch
        (4, 5, 3, 0, 0),       // boot: BE_RANGE
        (4, 5, 8, 0, 0),       // boot: stale error skipped, ACK accepted
        (4, 5, 1, 2, 0),       // boot: lost twice, answered on the third try
        (5, 0, 0, 0, 0),       // sscmode console -> $01
        (5, 2, 0, 0, 0),       // sscmode "text" refused by choices
        (6, 2, 0, 0, 0),       // Bench.sscmode(2) refused
        (7, 0, 0, 0, 0),       // serial 9600 8N1
        (7, 1, 0, 0, 0),       // serial 19200 8N1
        (8, 1, 0, 0, 0),       // text: high bits stripped
        (8, 0, 0, 0, 0),       // text: CR -> LF
        (9, 0, 1, 0, 0),       // boot --unit "-1" refused
        (9, 2, 1, 0, 0),       // boot --unit "x" refused by argparse
        (9, 5, 1, 0, 0),       // boot --unit " 2" accepted as 2
    ];
    raw.iter().map(|&(kind, a, b, c, d)| AbwInput { kind, a, b, c, d }).collect()
}

fn gen_abw(g: &mut Source) -> AbwCase {
    let mut inputs: Vec<AbwInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = abw_witness_inputs(),
        1 => {
            for (kind, a, b, c, d) in [
                (0u8, 0u8, 0u8, 0u8, 0u8),
                (0, 16, 255, 0, 0),
                (1, 0, 0, 0, 0),
                (1, 4, 255, 16, 255),
                (2, 0, 0, 0, 0),
                (2, 8, 0, 0, 0),
                (3, 0, 0, 0, 0),
                (3, 8, 0, 0, 0),
                (4, 1, 1, 0, 0),
                (4, 8, 8, 0, 0),
                (5, 1, 0, 0, 0),
                (6, 1, 0, 0, 0),
                (7, 2, 0, 0, 0),
                (8, 4, 0, 0, 0),
                (9, 3, 1, 0, 0),
            ] {
                inputs.push(AbwInput { kind, a, b, c, d });
            }
        }
        2 => {
            inputs = vec![
                AbwInput { kind: 1, a: 2, b: 0x12, c: 5, d: 0x77 },
                AbwInput { kind: 3, a: 2, b: 0, c: 0, d: 0 },
                AbwInput { kind: 4, a: 5, b: 4, c: 0, d: 0 },
                AbwInput { kind: 4, a: 5, b: 5, c: 0, d: 0 },
                AbwInput { kind: 5, a: 3, b: 0, c: 0, d: 0 },
                AbwInput { kind: 6, a: 0, b: 0, c: 0, d: 0 },
                AbwInput { kind: 8, a: 2, b: 0, c: 0, d: 0 },
                AbwInput { kind: 9, a: 1, b: 1, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=8);
            for _ in 0..n {
                inputs.push(abw_input(g));
            }
        }
        _ => inputs.push(abw_input(g)),
    }
    inputs.truncate(ABW_MAX_INPUTS);
    AbwCase { inputs }
}

fn shrink_abw(c: &AbwCase, visitor: &mut dyn FnMut(AbwCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: AbwCase, visitor: &mut dyn FnMut(AbwCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(AbwCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_abw(c: &AbwCase, g: &mut Source) -> AbwCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = abw_input(g);
    } else if m.inputs.len() < ABW_MAX_INPUTS {
        m.inputs.push(abw_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2benchctl_wire slice, shrinker/mutator attached.
pub fn abw_gen() -> impl ephyra::Gen<Value = AbwCase> {
    gen_abw.with_shrink(shrink_abw).with_mutate(mutate_abw).boxed()
}

// ---- a2boot_auto_select slice (A2-1325, ROCK-60) ----

/// Upper bound on cases per `BasCase` (witness bundle needs 12 scenarios).
pub const BAS_MAX_INPUTS: usize = 12;

/// One a2boot_auto_select scenario. `kind` selects:
///   0 count_banks ceiling (a bank-variant-idx 0..=7)
///   1 mx_mount magic/zone validation (a mount-variant-idx 0..=7)
///   2 stage1 unit selection (a unit-variant-idx 0..=7)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BasInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BasCase {
    pub inputs: Vec<BasInput>,
}

impl BasCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= BAS_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0..=2 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn bas_input(g: &mut Source) -> BasInput {
    let kind = g.int(0u8..=2);
    BasInput { kind, a: g.int(0u8..=7), b: 0, c: 0, d: 0 }
}

fn bas_witness_inputs() -> Vec<BasInput> {
    let raw: [(u8, u8, u8, u8, u8); 12] = [
        (0, 6, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (0, 0, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (1, 3, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 3, 0, 0, 0),
        (0, 3, 0, 0, 0),
        (1, 2, 0, 0, 0),
        (1, 5, 0, 0, 0),
        (2, 5, 0, 0, 0),
        (0, 5, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| BasInput { kind, a, b, c, d }).collect()
}

fn gen_bas(g: &mut Source) -> BasCase {
    let mut inputs: Vec<BasInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = bas_witness_inputs(),
        1 => {
            for (kind, a) in [(0u8, 1u8), (0, 2), (1, 1), (1, 6), (2, 6), (2, 4)] {
                inputs.push(BasInput { kind, a, b: 0, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                BasInput { kind: 0, a: 7, b: 0, c: 0, d: 0 },
                BasInput { kind: 1, a: 4, b: 0, c: 0, d: 0 },
                BasInput { kind: 1, a: 7, b: 0, c: 0, d: 0 },
                BasInput { kind: 2, a: 1, b: 0, c: 0, d: 0 },
                BasInput { kind: 2, a: 7, b: 0, c: 0, d: 0 },
                BasInput { kind: 0, a: 3, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=BAS_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(bas_input(g));
            }
        }
        _ => inputs.push(bas_input(g)),
    }
    inputs.truncate(BAS_MAX_INPUTS);
    BasCase { inputs }
}

fn shrink_bas(c: &BasCase, visitor: &mut dyn FnMut(BasCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: BasCase, visitor: &mut dyn FnMut(BasCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(BasCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_bas(c: &BasCase, g: &mut Source) -> BasCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = bas_input(g);
    } else if m.inputs.len() < BAS_MAX_INPUTS {
        m.inputs.push(bas_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2boot_auto_select slice, shrinker/mutator attached.
pub fn bas_gen() -> impl ephyra::Gen<Value = BasCase> {
    gen_bas.with_shrink(shrink_bas).with_mutate(mutate_bas).boxed()
}

// ---- ksock_udp_reply slice (A2-1323, ROCK-59) ----

/// Upper bound on cases per `KurCase` (the mutation witness needs 18).
pub const KUR_MAX_INPUTS: usize = 18;
/// Pool sizes (the tables live in `ksock_udp_reply`).
pub const KUR_RES_POOL: usize = 8;
pub const KUR_TYPE_POOL: usize = 4;
pub const KUR_ADDR_POOL: usize = 4;
pub const KUR_PORT_POOL: usize = 4;
pub const KUR_FD_POOL: usize = 4;
pub const KUR_ACC1_POOL: usize = 4;
pub const KUR_ACC2_POOL: usize = 3;
pub const KUR_XRET_POOL: usize = 2;
pub const KUR_LSTAT_POOL: usize = 3;
pub const KUR_CAPLEN_POOL: usize = 8;
pub const KUR_BUFHI_POOL: usize = 5;
pub const KUR_BUFLO_POOL: usize = 3;
pub const KUR_WLEN_POOL: usize = 7;
pub const KUR_ROOM_POOL: usize = 6;
pub const KUR_DGRAM_POOL: usize = 6;
pub const KUR_CALLER_POOL: usize = 5;
pub const KUR_SENDER_POOL: usize = 3;
pub const KUR_TBUF_POOL: usize = 6;
pub const KUR_TCALL_POOL: usize = 5;
pub const KUR_RPLEN_POOL: usize = 6;
pub const KUR_RPSTAT_POOL: usize = 2;
pub const KUR_RPLY_POOL: usize = 4;

/// One ksock/net_udp/w5100 scenario. `kind` selects:
///   0 ksock_open:   a = scripted `SYS_NET` result, b = type, c = peer
///                   address, d = port/lport indices
///   1 ksock_listen: a = result, b = local port
///   2 ksock_accept: a = O_NONBLOCK, b = poll failure, c = first try
///                   result, d = second try result
///   3 ksock_status: a = result, b = fd
///   4 net_send_udp: a = `xact` rc, b = FujiNet status, c = hostport,
///                   d = payload length class (bit 2 = NULL data)
///   5 sk_checkbuf:  a = proto, b = len, c = buffer hi, d = buffer lo
///   6 sk_write:     a = proto, b = len, c = ring room
///   7 sk_read UDP:  a = datagram len, b = caller len, c = sender
///   8 sk_read TCP:  a = buffered, b = caller len
///   9 ping reply:   a = reply len, b = status, c = reply bytes
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct KurInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct KurCase {
    pub inputs: Vec<KurInput>,
}

impl KurCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= KUR_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => (i.a as usize) < KUR_RES_POOL
                    && (i.b as usize) < KUR_TYPE_POOL
                    && (i.c as usize) < KUR_ADDR_POOL
                    && (i.d as usize) < KUR_PORT_POOL * KUR_PORT_POOL,
                1 => (i.a as usize) < KUR_RES_POOL && (i.b as usize) < KUR_PORT_POOL,
                2 => i.a < 2
                    && i.b < 2
                    && (i.c as usize) < KUR_ACC1_POOL
                    && (i.d as usize) < KUR_ACC2_POOL,
                3 => (i.a as usize) < KUR_RES_POOL && (i.b as usize) < KUR_FD_POOL,
                4 => (i.a as usize) < KUR_XRET_POOL
                    && (i.b as usize) < KUR_LSTAT_POOL
                    && (i.c as usize) < 6
                    && i.d < 8,
                5 => i.a < 2
                    && (i.b as usize) < KUR_CAPLEN_POOL
                    && (i.c as usize) < KUR_BUFHI_POOL
                    && (i.d as usize) < KUR_BUFLO_POOL,
                6 => i.a < 2
                    && (i.b as usize) < KUR_WLEN_POOL
                    && (i.c as usize) < KUR_ROOM_POOL
                    && i.d == 0,
                7 => (i.a as usize) < KUR_DGRAM_POOL
                    && (i.b as usize) < KUR_CALLER_POOL
                    && (i.c as usize) < KUR_SENDER_POOL
                    && i.d == 0,
                8 => (i.a as usize) < KUR_TBUF_POOL
                    && (i.b as usize) < KUR_TCALL_POOL
                    && i.c == 0
                    && i.d == 0,
                9 => (i.a as usize) < KUR_RPLEN_POOL
                    && (i.b as usize) < KUR_RPSTAT_POOL
                    && (i.c as usize) < KUR_RPLY_POOL
                    && i.d == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn kur_input(g: &mut Source) -> KurInput {
    match g.int(0u32..10) {
        0 => KurInput {
            kind: 0,
            a: g.int(0u8..KUR_RES_POOL as u8),
            b: g.int(0u8..KUR_TYPE_POOL as u8),
            c: g.int(0u8..KUR_ADDR_POOL as u8),
            d: g.int(0u8..(KUR_PORT_POOL * KUR_PORT_POOL) as u8),
        },
        1 => KurInput {
            kind: 1,
            a: g.int(0u8..KUR_RES_POOL as u8),
            b: g.int(0u8..KUR_PORT_POOL as u8),
            c: 0,
            d: 0,
        },
        2 => KurInput {
            kind: 2,
            a: g.int(0u8..2),
            b: g.int(0u8..2),
            c: g.int(0u8..KUR_ACC1_POOL as u8),
            d: g.int(0u8..KUR_ACC2_POOL as u8),
        },
        3 => KurInput {
            kind: 3,
            a: g.int(0u8..KUR_RES_POOL as u8),
            b: g.int(0u8..KUR_FD_POOL as u8),
            c: 0,
            d: 0,
        },
        4 => KurInput {
            kind: 4,
            a: g.int(0u8..KUR_XRET_POOL as u8),
            b: g.int(0u8..KUR_LSTAT_POOL as u8),
            c: g.int(0u8..6),
            d: g.int(0u8..8),
        },
        5 => KurInput {
            kind: 5,
            a: g.int(0u8..2),
            b: g.int(0u8..KUR_CAPLEN_POOL as u8),
            c: g.int(0u8..KUR_BUFHI_POOL as u8),
            d: g.int(0u8..KUR_BUFLO_POOL as u8),
        },
        6 => KurInput {
            kind: 6,
            a: g.int(0u8..2),
            b: g.int(0u8..KUR_WLEN_POOL as u8),
            c: g.int(0u8..KUR_ROOM_POOL as u8),
            d: 0,
        },
        7 => KurInput {
            kind: 7,
            a: g.int(0u8..KUR_DGRAM_POOL as u8),
            b: g.int(0u8..KUR_CALLER_POOL as u8),
            c: g.int(0u8..KUR_SENDER_POOL as u8),
            d: 0,
        },
        8 => KurInput {
            kind: 8,
            a: g.int(0u8..KUR_TBUF_POOL as u8),
            b: g.int(0u8..KUR_TCALL_POOL as u8),
            c: 0,
            d: 0,
        },
        _ => KurInput {
            kind: 9,
            a: g.int(0u8..KUR_RPLEN_POOL as u8),
            b: g.int(0u8..KUR_RPSTAT_POOL as u8),
            c: g.int(0u8..KUR_RPLY_POOL as u8),
            d: 0,
        },
    }
}

/// The mutation witness bundle: one tripwire per non-clean mutation.
pub fn kur_witness_inputs() -> Vec<KurInput> {
    let mk = |kind: u8, a: u8, b: u8, c: u8, d: u8| KurInput { kind, a, b, c, d };
    vec![
        mk(0, 0, 3, 3, 10), // marshal: fd 3, type 3, peer 1.2.3.4, ports 6500/6500
        mk(0, 1, 1, 0, 0),  // result 0x12F: ENODEV, never a descriptor
        mk(1, 0, 2, 0, 0),  // listen: fd 3, port 6500
        mk(2, 1, 0, 1, 0),  // accept: O_NONBLOCK EAGAIN keeps EAGAIN
        mk(3, 2, 2, 0, 0),  // status: NETOP_SSTAT + mapped EINVAL
        mk(4, 0, 0, 1, 2),  // send: max-fit 188 payload
        mk(4, 0, 0, 0, 0),  // send: zero payload, NUL kept
        mk(4, 0, 0, 2, 0),  // send: empty hostport is EINVAL
        mk(4, 0, 0, 4, 1),  // send: 190-byte hostport, 1-byte payload fits
        mk(4, 0, 0, 1, 4),  // send: NULL data with length 0 is fine
        mk(4, 0, 1, 0, 1),  // send: non-OK status fails
        mk(5, 0, 7, 0, 0),  // checkbuf TCP 2049 -> want 512
        mk(5, 1, 7, 0, 0),  // checkbuf UDP 2049 -> want 2048
        mk(6, 1, 6, 2, 0),  // UDP write 2049 is EINVAL whole, never a chunk
        mk(7, 2, 2, 0, 0),  // UDP read of 10 into 100: moved 10, peer sender
        mk(9, 4, 0, 0, 0),  // reply: rtt 12, IPv4 4.2.2.1
        mk(9, 1, 0, 2, 0),  // reply: 1 byte leaves RTT untouched
        mk(9, 4, 1, 0, 0),  // reply: non-success status fails
    ]
}

fn gen_kur(g: &mut Source) -> KurCase {
    let mut inputs: Vec<KurInput> = Vec::new();
    match g.int(0u32..7) {
        0 => inputs = kur_witness_inputs(),
        1 => {
            for (kind, a, b, c, d) in [
                (0u8, 4u8, 1u8, 2u8, 6u8),
                (0, 1, 2, 0, 3),
                (1, 4, 3, 0, 0),
                (2, 0, 1, 2, 1),
                (3, 0, 3, 0, 0),
                (2, 1, 1, 1, 2),
            ] {
                inputs.push(KurInput { kind, a, b, c, d });
            }
        }
        2 => {
            for (a, b, c, d) in [
                (0u8, 0u8, 0u8, 3u8),
                (1, 0, 0, 1),
                (0, 1, 5, 6),
                (0, 2, 2, 0),
                (0, 0, 3, 2),
                (1, 2, 1, 7),
            ] {
                inputs.push(KurInput { kind: 4, a, b, c, d });
            }
        }
        3 => {
            for (kind, a, b, c, d) in [
                (5u8, 1u8, 7u8, 2u8, 1u8),
                (6, 0, 5, 3, 0),
                (7, 4, 1, 1, 0),
                (8, 3, 2, 0, 0),
                (5, 0, 3, 1, 2),
                (6, 1, 4, 0, 0),
            ] {
                inputs.push(KurInput { kind, a, b, c, d });
            }
        }
        4 => {
            for (a, b, c) in [(4u8, 0u8, 0u8), (1, 0, 1), (0, 0, 2), (2, 1, 3), (3, 0, 0)] {
                inputs.push(KurInput { kind: 9, a, b, c, d: 0 });
            }
        }
        5 => {
            let n = g.int(2usize..=KUR_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(kur_input(g));
            }
        }
        _ => inputs.push(kur_input(g)),
    }
    inputs.truncate(KUR_MAX_INPUTS);
    KurCase { inputs }
}

fn shrink_kur(c: &KurCase, visitor: &mut dyn FnMut(KurCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: KurCase,
                     visitor: &mut dyn FnMut(KurCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(KurCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => {
                    v.inputs[i].a = 0;
                    true
                }
                1 if old.b != 0 => {
                    v.inputs[i].b = 0;
                    true
                }
                2 if old.c != 0 => {
                    v.inputs[i].c = 0;
                    true
                }
                3 if old.d != 0 => {
                    v.inputs[i].d = 0;
                    true
                }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_kur(c: &KurCase, g: &mut Source) -> KurCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = kur_input(g);
    } else if m.inputs.len() < KUR_MAX_INPUTS {
        m.inputs.push(kur_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the ksock_udp_reply slice, shrinker/mutator attached.
pub fn kur_gen() -> impl ephyra::Gen<Value = KurCase> {
    gen_kur.with_shrink(shrink_kur).with_mutate(mutate_kur).boxed()
}

// ---- ksock_udp_mailbox slice (A2-1327, ROCK-61) ----

/// Upper bound on cases per `KumCase` (witness bundle needs 12 scenarios).
pub const KUM_MAX_INPUTS: usize = 12;

/// One ksock_udp_mailbox scenario. `kind` selects:
///   0 mailbox receive (a recv-variant-idx 0..=7)
///   1 mailbox send (a send-variant-idx 0..=7)
///   2 poll/status readiness (a poll-variant-idx 0..=7)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct KumInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct KumCase {
    pub inputs: Vec<KumInput>,
}

impl KumCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= KUM_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0..=2 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn kum_input(g: &mut Source) -> KumInput {
    let kind = g.int(0u8..=2);
    KumInput { kind, a: g.int(0u8..=7), b: 0, c: 0, d: 0 }
}

fn kum_witness_inputs() -> Vec<KumInput> {
    let raw: [(u8, u8, u8, u8, u8); 12] = [
        (0, 4, 0, 0, 0),
        (0, 3, 0, 0, 0),
        (1, 2, 0, 0, 0),
        (1, 3, 0, 0, 0),
        (0, 0, 0, 0, 0),
        (2, 1, 0, 0, 0),
        (2, 2, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 3, 0, 0, 0),
        (0, 2, 0, 0, 0),
        (1, 1, 0, 0, 0),
        (2, 4, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| KumInput { kind, a, b, c, d }).collect()
}

fn gen_kum(g: &mut Source) -> KumCase {
    let mut inputs: Vec<KumInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = kum_witness_inputs(),
        1 => {
            for (kind, a) in [(0u8, 1u8), (0, 6), (1, 5), (1, 7), (2, 6), (2, 7)] {
                inputs.push(KumInput { kind, a, b: 0, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                KumInput { kind: 0, a: 5, b: 0, c: 0, d: 0 },
                KumInput { kind: 0, a: 7, b: 0, c: 0, d: 0 },
                KumInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
                KumInput { kind: 1, a: 4, b: 0, c: 0, d: 0 },
                KumInput { kind: 2, a: 5, b: 0, c: 0, d: 0 },
                KumInput { kind: 2, a: 6, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=KUM_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(kum_input(g));
            }
        }
        _ => inputs.push(kum_input(g)),
    }
    inputs.truncate(KUM_MAX_INPUTS);
    KumCase { inputs }
}

fn shrink_kum(c: &KumCase, visitor: &mut dyn FnMut(KumCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: KumCase, visitor: &mut dyn FnMut(KumCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(KumCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_kum(c: &KumCase, g: &mut Source) -> KumCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = kum_input(g);
    } else if m.inputs.len() < KUM_MAX_INPUTS {
        m.inputs.push(kum_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the ksock_udp_mailbox slice, shrinker/mutator attached.
pub fn kum_gen() -> impl ephyra::Gen<Value = KumCase> {
    gen_kum.with_shrink(shrink_kum).with_mutate(mutate_kum).boxed()
}

// ---- a2boot_c010_uname slice (A2-1331, ROCK-62) ----

/// Upper bound on cases per `AcuCase` (the witness bundle needs 28).
pub const ACU_MAX_INPUTS: usize = 28;

/// One a2boot_c010_uname scenario. `kind` selects:
///   0 keyboard/strobe (`a` stale class 0..=6, `b` fresh class 0..=6,
///     `c` frame selector 0..=7, `d` unused)
///   1 release stamp (`a` file state 0..=9, `b` sha selector 0..=3,
///     `c` utc selector 0..=3, `d` uname mode 0..=3)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AcuInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AcuCase {
    pub inputs: Vec<AcuInput>,
}

impl AcuCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= ACU_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.a <= 6 && i.b <= 6 && i.c <= 7 && i.d == 0,
                1 => i.a <= 9 && i.b <= 3 && i.c <= 3 && i.d <= 3,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn acu_input(g: &mut Source) -> AcuInput {
    let kind = g.int(0u8..=1);
    if kind == 0 {
        AcuInput { kind, a: g.int(0u8..=6), b: g.int(0u8..=6), c: g.int(0u8..=7), d: 0 }
    } else {
        AcuInput { kind, a: g.int(0u8..=9), b: g.int(0u8..=3), c: g.int(0u8..=3), d: g.int(0u8..=3) }
    }
}

fn acu_witness_inputs() -> Vec<AcuInput> {
    let raw: [(u8, u8, u8, u8, u8); 28] = [
        (0, 0, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (0, 1, 0, 0, 0),
        (0, 6, 0, 0, 0),
        (0, 0, 4, 1, 0),
        (0, 0, 2, 1, 0),
        (0, 0, 3, 2, 0),
        (0, 0, 5, 3, 0),
        (0, 0, 1, 6, 0),
        (0, 4, 1, 5, 0),
        (0, 1, 2, 1, 0),
        (0, 4, 4, 7, 0),
        (1, 0, 0, 0, 2),
        (1, 0, 1, 1, 2),
        (1, 0, 2, 2, 2),
        (1, 0, 1, 0, 2),
        (1, 4, 0, 0, 1),
        (1, 5, 0, 0, 1),
        (1, 7, 0, 0, 1),
        (1, 9, 0, 0, 1),
        (1, 6, 0, 0, 1),
        (1, 8, 0, 0, 1),
        (1, 1, 0, 0, 1),
        (1, 2, 0, 0, 1),
        (1, 3, 0, 0, 1),
        (1, 1, 3, 3, 2),
        (1, 0, 0, 0, 0),
        (1, 0, 0, 0, 3),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| AcuInput { kind, a, b, c, d }).collect()
}

fn gen_acu(g: &mut Source) -> AcuCase {
    let mut inputs: Vec<AcuInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = acu_witness_inputs(),
        1 => {
            for (a, b, c) in [(0u8, 0u8, 0u8), (4, 0, 0), (1, 0, 0), (0, 4, 1), (0, 2, 1), (0, 3, 2)] {
                inputs.push(AcuInput { kind: 0, a, b, c, d: 0 });
            }
        }
        2 => {
            for (a, b, c, d) in [(0u8, 0u8, 0u8, 2u8), (4, 0, 0, 1), (5, 0, 0, 1), (9, 0, 0, 1), (1, 0, 0, 1), (2, 0, 0, 1)] {
                inputs.push(AcuInput { kind: 1, a, b, c, d });
            }
        }
        3 => {
            let n = g.int(2usize..=ACU_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(acu_input(g));
            }
        }
        _ => inputs.push(acu_input(g)),
    }
    inputs.truncate(ACU_MAX_INPUTS);
    AcuCase { inputs }
}

fn shrink_acu(c: &AcuCase, visitor: &mut dyn FnMut(AcuCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: AcuCase, visitor: &mut dyn FnMut(AcuCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(AcuCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..5usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                4 => { v.inputs[i].kind = 0; v.inputs[i].a = 0; v.inputs[i].b = 0; v.inputs[i].c = 0; v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled && v.in_support() {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_acu(c: &AcuCase, g: &mut Source) -> AcuCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = acu_input(g);
    } else if m.inputs.len() < ACU_MAX_INPUTS {
        m.inputs.push(acu_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2boot_c010_uname slice, shrinker/mutator attached.
pub fn acu_gen() -> impl ephyra::Gen<Value = AcuCase> {
    gen_acu.with_shrink(shrink_acu).with_mutate(mutate_acu).boxed()
}

// ---- msh_line_edit slice (A2-1332, ROCK-63) ----

/// Upper bound on cases per `MleCase` (witness bundle needs 12 scenarios).
pub const MLE_MAX_INPUTS: usize = 12;

/// One msh_line_edit scenario. `kind` selects:
///   0 edit ops (insert/backspace/forward-delete, a edit-variant-idx)
///   1 ctrl ops (^A/^E/^U, a ctrl-variant-idx)
///   2 ^K history-up (a hist-variant-idx)
///   3 TAB completion (a tab-variant-idx)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MleInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MleCase {
    pub inputs: Vec<MleInput>,
}

impl MleCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= MLE_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0..=3 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn mle_input(g: &mut Source) -> MleInput {
    let kind = g.int(0u8..=3);
    MleInput { kind, a: g.int(0u8..=7), b: 0, c: 0, d: 0 }
}

fn mle_witness_inputs() -> Vec<MleInput> {
    let raw: [(u8, u8, u8, u8, u8); 12] = [
        (0, 0, 0, 0, 0),
        (0, 2, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (0, 6, 0, 0, 0),
        (1, 2, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (3, 0, 0, 0, 0),
        (3, 5, 0, 0, 0),
        (3, 6, 0, 0, 0),
        (3, 4, 0, 0, 0),
        (3, 7, 0, 0, 0),
        (3, 3, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| MleInput { kind, a, b, c, d }).collect()
}

fn gen_mle(g: &mut Source) -> MleCase {
    let mut inputs: Vec<MleInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = mle_witness_inputs(),
        1 => {
            for (kind, a) in [(0u8, 1u8), (0, 3), (1, 0), (2, 3), (3, 1), (3, 2)] {
                inputs.push(MleInput { kind, a, b: 0, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                MleInput { kind: 0, a: 7, b: 0, c: 0, d: 0 },
                MleInput { kind: 1, a: 5, b: 0, c: 0, d: 0 },
                MleInput { kind: 2, a: 6, b: 0, c: 0, d: 0 },
                MleInput { kind: 3, a: 3, b: 0, c: 0, d: 0 },
                MleInput { kind: 3, a: 1, b: 0, c: 0, d: 0 },
                MleInput { kind: 0, a: 4, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=MLE_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(mle_input(g));
            }
        }
        _ => inputs.push(mle_input(g)),
    }
    inputs.truncate(MLE_MAX_INPUTS);
    MleCase { inputs }
}

fn shrink_mle(c: &MleCase, visitor: &mut dyn FnMut(MleCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: MleCase, visitor: &mut dyn FnMut(MleCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(MleCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_mle(c: &MleCase, g: &mut Source) -> MleCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = mle_input(g);
    } else if m.inputs.len() < MLE_MAX_INPUTS {
        m.inputs.push(mle_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the msh_line_edit slice, shrinker/mutator attached.
pub fn mle_gen() -> impl ephyra::Gen<Value = MleCase> {
    gen_mle.with_shrink(shrink_mle).with_mutate(mutate_mle).boxed()
}

// ---- userdb_core slice (A2-1339, ROCK-66) ----

/// Upper bound on cases per `UdbCase` (witness bundle needs 13 scenarios).
pub const UDB_MAX_INPUTS: usize = 13;

/// One userdb_core scenario. `kind` selects:
///   0 valid name (a name-idx 0..=15)
///   1 parse scenario (a scenario-idx 0..=7)
///   2 next uid (a scenario-idx 0..=7)
///   3 uid used (a scenario-idx 0..=7, b uid-idx 0..=7)
///   4 find by name (a scenario-idx 0..=7, b find-idx 0..=11)
///   5 build line (a variant-idx 0..=5)
///   6 insert line (a scenario-idx 0..=7, b insert-idx 0..=4)
///   7 remove by name (a scenario-idx 0..=7, b find-idx 0..=11)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct UdbInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct UdbCase {
    pub inputs: Vec<UdbInput>,
}

impl UdbCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= UDB_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0 => i.a <= 15 && i.b == 0 && i.c == 0 && i.d == 0,
                    1 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    2 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    3 => i.a <= 7 && i.b <= 7 && i.c == 0 && i.d == 0,
                    4 => i.a <= 7 && i.b <= 11 && i.c == 0 && i.d == 0,
                    5 => i.a <= 5 && i.b == 0 && i.c == 0 && i.d == 0,
                    6 => i.a <= 7 && i.b <= 4 && i.c == 0 && i.d == 0,
                    7 => i.a <= 7 && i.b <= 11 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn udb_input(g: &mut Source) -> UdbInput {
    let kind = g.int(0u8..=7);
    let (a, b) = match kind {
        0 => (g.int(0u8..=15), 0),
        1 | 2 => (g.int(0u8..=7), 0),
        3 => (g.int(0u8..=7), g.int(0u8..=7)),
        4 | 7 => (g.int(0u8..=7), g.int(0u8..=11)),
        5 => (g.int(0u8..=5), 0),
        _ => (g.int(0u8..=7), g.int(0u8..=4)),
    };
    UdbInput { kind, a, b, c: 0, d: 0 }
}

fn udb_witness_inputs() -> Vec<UdbInput> {
    let raw: [(u8, u8, u8, u8, u8); 13] = [
        (0, 9, 0, 0, 0),
        (0, 5, 0, 0, 0),
        (0, 14, 0, 0, 0),
        (5, 0, 0, 0, 0),
        (5, 1, 0, 0, 0),
        (5, 2, 0, 0, 0),
        (2, 5, 0, 0, 0),
        (2, 7, 0, 0, 0),
        (6, 0, 2, 0, 0),
        (6, 1, 0, 0, 0),
        (7, 0, 1, 0, 0),
        (1, 4, 0, 0, 0),
        (4, 0, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| UdbInput { kind, a, b, c, d }).collect()
}

fn gen_udb(g: &mut Source) -> UdbCase {
    let mut inputs: Vec<UdbInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = udb_witness_inputs(),
        1 => {
            for (kind, a, b) in [(0u8, 0u8, 0u8), (1, 3, 0), (2, 0, 0), (3, 0, 2), (4, 7, 4), (5, 5, 0), (6, 0, 1), (7, 0, 0)] {
                inputs.push(UdbInput { kind, a, b, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                UdbInput { kind: 0, a: 10, b: 0, c: 0, d: 0 },
                UdbInput { kind: 1, a: 5, b: 0, c: 0, d: 0 },
                UdbInput { kind: 2, a: 6, b: 0, c: 0, d: 0 },
                UdbInput { kind: 3, a: 5, b: 4, c: 0, d: 0 },
                UdbInput { kind: 4, a: 3, b: 8, c: 0, d: 0 },
                UdbInput { kind: 5, a: 3, b: 0, c: 0, d: 0 },
                UdbInput { kind: 6, a: 2, b: 3, c: 0, d: 0 },
                UdbInput { kind: 7, a: 7, b: 5, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=UDB_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(udb_input(g));
            }
        }
        _ => inputs.push(udb_input(g)),
    }
    inputs.truncate(UDB_MAX_INPUTS);
    UdbCase { inputs }
}

fn shrink_udb(c: &UdbCase, visitor: &mut dyn FnMut(UdbCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: UdbCase, visitor: &mut dyn FnMut(UdbCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(UdbCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_udb(c: &UdbCase, g: &mut Source) -> UdbCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = udb_input(g);
    } else if m.inputs.len() < UDB_MAX_INPUTS {
        m.inputs.push(udb_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the userdb_core slice, shrinker/mutator attached.
pub fn udb_gen() -> impl ephyra::Gen<Value = UdbCase> {
    gen_udb.with_shrink(shrink_udb).with_mutate(mutate_udb).boxed()
}

// ---- spflash_direct_root slice (A2-1344, ROCK-67) ----

/// Upper bound on cases per `SdrCase` (witness bundle needs 17 scenarios).
pub const SDR_MAX_INPUTS: usize = 17;

/// One spflash_direct_root scenario. `kind` selects:
///   0 decode (a raw SYS_DEVLIST byte)
///   1 devset (a dev-list idx, b fallback idx)
///   2 resolve (a vol idx, b names idx, c dev idx, d = mounted*16+combo)
///   3 status+guard (a SDR_SCEN idx, b target idx)
///   4 guard (a target idx, b root idx)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SdrInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SdrCase {
    pub inputs: Vec<SdrInput>,
}

impl SdrCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= SDR_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.b == 0 && i.c == 0 && i.d == 0,
                1 => i.a <= 7 && i.b <= 2 && i.c == 0 && i.d == 0,
                2 => i.a <= 7 && i.b <= 7 && i.c <= 7 && i.d <= 95,
                3 => i.a <= 19 && i.b <= 9 && i.c == 0 && i.d == 0,
                4 => i.a <= 9 && i.b <= 9 && i.c == 0 && i.d == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn sdr_input(g: &mut Source) -> SdrInput {
    let kind = g.int(0u8..=4);
    match kind {
        0 => SdrInput { kind, a: g.int(0u8..=255), b: 0, c: 0, d: 0 },
        1 => SdrInput { kind, a: g.int(0u8..=7), b: g.int(0u8..=2), c: 0, d: 0 },
        2 => SdrInput { kind, a: g.int(0u8..=7), b: g.int(0u8..=7), c: g.int(0u8..=7), d: g.int(0u8..=95) },
        3 => SdrInput { kind, a: g.int(0u8..=19), b: g.int(0u8..=9), c: 0, d: 0 },
        _ => SdrInput { kind, a: g.int(0u8..=9), b: g.int(0u8..=9), c: 0, d: 0 },
    }
}

pub fn sdr_witness_inputs() -> Vec<SdrInput> {
    // One tripwire per mutation family (see spflash_direct_root::SDR_MUTATIONS).
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 0x70, 0, 0, 0),
        (0, 0x00, 0, 0, 0),
        (0, 0x30, 0, 0, 0),
        (1, 3, 0, 0, 0),
        (1, 5, 1, 0, 0),
        (1, 6, 1, 0, 0),
        (1, 2, 0, 0, 0),
        (2, 0, 0, 1, 0),
        (2, 0, 0, 1, 4),
        (2, 0, 0, 1, 1),
        (2, 6, 0, 0, 0),
        (2, 0, 0, 1, 32),
        (2, 0, 0, 1, 6),
        (3, 4, 2, 0, 0),
        (3, 6, 2, 0, 0),
        (3, 9, 2, 0, 0),
        (4, 0, 9, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| SdrInput { kind, a, b, c, d }).collect()
}

fn gen_sdr(g: &mut Source) -> SdrCase {
    let mut inputs: Vec<SdrInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = sdr_witness_inputs(),
        1 => {
            for (kind, a, b, c, d) in [
                (0u8, 0x70u8, 0u8, 0u8, 0u8),
                (0, 0x00, 0, 0, 0),
                (1, 1, 0, 0, 0),
                (1, 5, 1, 0, 0),
                (2, 0, 0, 1, 4),
                (2, 0, 0, 1, 1),
                (2, 0, 0, 1, 0),
                (3, 4, 2, 0, 0),
                (4, 2, 2, 0, 0),
            ] {
                inputs.push(SdrInput { kind, a, b, c, d });
            }
        }
        2 => {
            inputs = vec![
                SdrInput { kind: 0, a: 0xFF, b: 0, c: 0, d: 0 },
                SdrInput { kind: 1, a: 2, b: 2, c: 0, d: 0 },
                SdrInput { kind: 2, a: 6, b: 0, c: 0, d: 32 },
                SdrInput { kind: 2, a: 3, b: 3, c: 4, d: 0 },
                SdrInput { kind: 3, a: 9, b: 2, c: 0, d: 0 },
                SdrInput { kind: 3, a: 7, b: 9, c: 0, d: 0 },
                SdrInput { kind: 4, a: 9, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=SDR_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(sdr_input(g));
            }
        }
        _ => inputs.push(sdr_input(g)),
    }
    inputs.truncate(SDR_MAX_INPUTS);
    SdrCase { inputs }
}

fn shrink_sdr(c: &SdrCase, visitor: &mut dyn FnMut(SdrCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: SdrCase, visitor: &mut dyn FnMut(SdrCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(SdrCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_sdr(c: &SdrCase, g: &mut Source) -> SdrCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = sdr_input(g);
    } else if m.inputs.len() < SDR_MAX_INPUTS {
        m.inputs.push(sdr_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the spflash_direct_root slice, shrinker/mutator attached.
pub fn sdr_gen() -> impl ephyra::Gen<Value = SdrCase> {
    gen_sdr.with_shrink(shrink_sdr).with_mutate(mutate_sdr).boxed()
}

// ---- a2bench_by_handoff slice (A2-1345, ROCK-68) ----

/// Upper bound on cases per `AbhCase` (witness bundle needs 9 scenarios).
pub const ABH_MAX_INPUTS: usize = 12;

/// One a2bench_by_handoff scenario. `kind` selects:
///   0 go_boot magic/unit-source extraction (a=b=0)
///   1 go_boot staging addresses (a=b=0)
///   2 go_boot jump/order/register flags (a=b=0)
///   3 bench.c caller gating flags (a=b=0)
///   4 check-a2bench.py assertion flags (a=b=0)
///   5 a2bench.h documentation flags (a=b=0)
///   6 staged-bytes simulation, success (b unit-idx 0..=7)
///   7 staged-bytes simulation, failed boot (a=b=0)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AbhInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AbhCase {
    pub inputs: Vec<AbhInput>,
}

impl AbhCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= ABH_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0..=5 => i.a == 0 && i.b == 0 && i.c == 0 && i.d == 0,
                    6 => i.a == 0 && i.b <= 7 && i.c == 0 && i.d == 0,
                    7 => i.a == 0 && i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn abh_input(g: &mut Source) -> AbhInput {
    let kind = g.int(0u8..=7);
    let b = if kind == 6 { g.int(0u8..=7) } else { 0 };
    AbhInput { kind, a: 0, b, c: 0, d: 0 }
}

fn abh_witness_inputs() -> Vec<AbhInput> {
    let raw: [(u8, u8, u8, u8, u8); 9] = [
        (0, 0, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (6, 0, 1, 0, 0),
        (6, 0, 0, 0, 0),
        (3, 0, 0, 0, 0),
        (4, 0, 0, 0, 0),
        (5, 0, 0, 0, 0),
        (7, 0, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| AbhInput { kind, a, b, c, d }).collect()
}

fn gen_abh(g: &mut Source) -> AbhCase {
    let mut inputs: Vec<AbhInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = abh_witness_inputs(),
        1 => {
            for (kind, b) in [(0u8, 0u8), (1, 0), (2, 0), (6, 2), (3, 0), (4, 0), (5, 0), (7, 0)] {
                inputs.push(AbhInput { kind, a: 0, b, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                AbhInput { kind: 6, a: 0, b: 3, c: 0, d: 0 },
                AbhInput { kind: 6, a: 0, b: 4, c: 0, d: 0 },
                AbhInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
                AbhInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
                AbhInput { kind: 7, a: 0, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=ABH_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(abh_input(g));
            }
        }
        _ => inputs.push(abh_input(g)),
    }
    inputs.truncate(ABH_MAX_INPUTS);
    AbhCase { inputs }
}

fn shrink_abh(c: &AbhCase, visitor: &mut dyn FnMut(AbhCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: AbhCase, visitor: &mut dyn FnMut(AbhCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(AbhCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_abh(c: &AbhCase, g: &mut Source) -> AbhCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = abh_input(g);
    } else if m.inputs.len() < ABH_MAX_INPUTS {
        m.inputs.push(abh_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2bench_by_handoff slice, shrinker/mutator attached.
pub fn abh_gen() -> impl ephyra::Gen<Value = AbhCase> {
    gen_abh.with_shrink(shrink_abh).with_mutate(mutate_abh).boxed()
}

// ---- a2boot_c010_release slice (A2-1347, ROCK-69) ----

/// Upper bound on cases per `AcrCase` (witness bundle needs 10 scenarios).
pub const ACR_MAX_INPUTS: usize = 12;

/// One a2boot_c010_release scenario. `kind` selects:
///   0 main.c pre-clear order flags (a=b=0)
///   1 sim.c stale fixture flags (a=b=0)
///   2 test-a2boot.sh assertion flags (a=b=0)
///   3 stage-2 BSS alias/ceiling flags (a=b=0)
///   4 image builder stamp flags (a=b=0)
///   5 patch 0031 reader flags (a=b=0)
///   6 uname render simulation (a variant-idx 0..=7)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AcrInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AcrCase {
    pub inputs: Vec<AcrInput>,
}

impl AcrCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= ACR_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0..=5 => i.a == 0 && i.b == 0 && i.c == 0 && i.d == 0,
                    6 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn acr_input(g: &mut Source) -> AcrInput {
    let kind = g.int(0u8..=6);
    let a = if kind == 6 { g.int(0u8..=7) } else { 0 };
    AcrInput { kind, a, b: 0, c: 0, d: 0 }
}

fn acr_witness_inputs() -> Vec<AcrInput> {
    let raw: [(u8, u8, u8, u8, u8); 10] = [
        (0, 0, 0, 0, 0),
        (6, 0, 0, 0, 0),
        (6, 3, 0, 0, 0),
        (6, 4, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (3, 0, 0, 0, 0),
        (4, 0, 0, 0, 0),
        (5, 0, 0, 0, 0),
        (6, 6, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| AcrInput { kind, a, b, c, d }).collect()
}

fn gen_acr(g: &mut Source) -> AcrCase {
    let mut inputs: Vec<AcrInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = acr_witness_inputs(),
        1 => {
            for (kind, a) in [(0u8, 0u8), (6, 7), (6, 1), (1, 0), (2, 0), (3, 0), (4, 0), (5, 0)] {
                inputs.push(AcrInput { kind, a, b: 0, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                AcrInput { kind: 6, a: 5, b: 0, c: 0, d: 0 },
                AcrInput { kind: 6, a: 2, b: 0, c: 0, d: 0 },
                AcrInput { kind: 6, a: 0, b: 0, c: 0, d: 0 },
                AcrInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
                AcrInput { kind: 5, a: 0, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=ACR_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(acr_input(g));
            }
        }
        _ => inputs.push(acr_input(g)),
    }
    inputs.truncate(ACR_MAX_INPUTS);
    AcrCase { inputs }
}

fn shrink_acr(c: &AcrCase, visitor: &mut dyn FnMut(AcrCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: AcrCase, visitor: &mut dyn FnMut(AcrCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(AcrCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_acr(c: &AcrCase, g: &mut Source) -> AcrCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = acr_input(g);
    } else if m.inputs.len() < ACR_MAX_INPUTS {
        m.inputs.push(acr_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2boot_c010_release slice, shrinker/mutator attached.
pub fn acr_gen() -> impl ephyra::Gen<Value = AcrCase> {
    gen_acr.with_shrink(shrink_acr).with_mutate(mutate_acr).boxed()
}

// ---- bye_unit_chainboot slice (A2-1352, ROCK-70) ----

/// Upper bound on cases per `BucCase` (witness bundle needs 10 scenarios).
pub const BUC_MAX_INPUTS: usize = 12;

/// One bye_unit_chainboot scenario. `kind` selects:
///   0 patch 0036 staging/validation flags (a=b=0)
///   1 handoff.h cross-check flags (a=b=0)
///   2 check-bye-unit.py assertion flags (a=b=0)
///   3 check-bye-args.py assertion flags (a=b=0)
///   4 bye.s CLI parse simulation (a variant-idx 0..=7)
///   5 PRC_BYE_UNIT validation simulation (a unit byte 0..=255)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BucInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BucCase {
    pub inputs: Vec<BucInput>,
}

impl BucCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= BUC_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0..=3 => i.a == 0 && i.b == 0 && i.c == 0 && i.d == 0,
                    4 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    5 => i.b == 0 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn buc_input(g: &mut Source) -> BucInput {
    let kind = g.int(0u8..=5);
    let a = match kind {
        4 => g.int(0u8..=7),
        5 => g.int(0u8..=255),
        _ => 0,
    };
    BucInput { kind, a, b: 0, c: 0, d: 0 }
}

fn buc_witness_inputs() -> Vec<BucInput> {
    let raw: [(u8, u8, u8, u8, u8); 10] = [
        (0, 0, 0, 0, 0),
        (4, 2, 0, 0, 0),
        (4, 3, 0, 0, 0),
        (4, 5, 0, 0, 0),
        (5, 8, 0, 0, 0),
        (5, 9, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (3, 0, 0, 0, 0),
        (4, 6, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| BucInput { kind, a, b, c, d }).collect()
}

fn gen_buc(g: &mut Source) -> BucCase {
    let mut inputs: Vec<BucInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = buc_witness_inputs(),
        1 => {
            for (kind, a) in [(0u8, 0u8), (4, 1), (4, 4), (5, 1), (5, 255), (1, 0), (2, 0), (3, 0)] {
                inputs.push(BucInput { kind, a, b: 0, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                BucInput { kind: 4, a: 7, b: 0, c: 0, d: 0 },
                BucInput { kind: 4, a: 0, b: 0, c: 0, d: 0 },
                BucInput { kind: 5, a: 0, b: 0, c: 0, d: 0 },
                BucInput { kind: 5, a: 10, b: 0, c: 0, d: 0 },
                BucInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=BUC_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(buc_input(g));
            }
        }
        _ => inputs.push(buc_input(g)),
    }
    inputs.truncate(BUC_MAX_INPUTS);
    BucCase { inputs }
}

fn shrink_buc(c: &BucCase, visitor: &mut dyn FnMut(BucCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: BucCase, visitor: &mut dyn FnMut(BucCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(BucCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_buc(c: &BucCase, g: &mut Source) -> BucCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = buc_input(g);
    } else if m.inputs.len() < BUC_MAX_INPUTS {
        m.inputs.push(buc_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the bye_unit_chainboot slice, shrinker/mutator attached.
pub fn buc_gen() -> impl ephyra::Gen<Value = BucCase> {
    gen_buc.with_shrink(shrink_buc).with_mutate(mutate_buc).boxed()
}

pub const SKR_MAX_INPUTS: usize = 12;

/// One spflash_kernel_root scenario. `kind` selects:
///   0 decode a reserved-word table entry (a 0..=23)
///   1 kernel stamp encode (a slot-table idx 0..=4, b unit-table idx 0..=4)
///   2 kernel-stamp precedence scenario (a 0..=7)
///   3 root-guard (a target 0..=9, b root+1 0..=9 where 0 means root -1)
///   4 stamp+decode round-trip (a slot-table idx, b unit-table idx)
///   5 decode with NULL out-params (a reserved-table idx)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SkrInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SkrCase {
    pub inputs: Vec<SkrInput>,
}

impl SkrCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= SKR_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                match i.kind {
                    0 | 5 => i.a <= 23 && i.b == 0 && i.c == 0 && i.d == 0,
                    1 | 4 => i.a <= 4 && i.b <= 4 && i.c == 0 && i.d == 0,
                    2 => i.a <= 7 && i.b == 0 && i.c == 0 && i.d == 0,
                    3 => i.a <= 9 && i.b <= 9 && i.c == 0 && i.d == 0,
                    _ => false,
                }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn skr_input(g: &mut Source) -> SkrInput {
    let kind = g.int(0u8..=5);
    let (a, b) = match kind {
        0 | 5 => (g.int(0u8..=23), 0),
        1 | 4 => (g.int(0u8..=4), g.int(0u8..=4)),
        2 => (g.int(0u8..=7), 0),
        _ => (g.int(0u8..=9), g.int(0u8..=9)),
    };
    SkrInput { kind, a, b, c: 0, d: 0 }
}

pub fn skr_witness_inputs_pub() -> Vec<SkrInput> {
    let raw: [(u8, u8, u8, u8, u8); 12] = [
        (0, 0, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (0, 5, 0, 0, 0),
        (0, 6, 0, 0, 0),
        (0, 7, 0, 0, 0),
        (0, 8, 0, 0, 0),
        (0, 9, 0, 0, 0),
        (0, 10, 0, 0, 0),
        (1, 2, 2, 0, 0),
        (1, 4, 2, 0, 0),
        (1, 2, 4, 0, 0),
        (2, 0, 0, 0, 0),
    ];
    raw.iter().map(|&(kind, a, b, c, d)| SkrInput { kind, a, b, c, d }).collect()
}

fn gen_skr(g: &mut Source) -> SkrCase {
    let mut inputs: Vec<SkrInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = skr_witness_inputs_pub(),
        1 => {
            for (kind, a, b) in [(0u8, 0u8, 0u8), (0, 4, 0), (0, 7, 0), (1, 2, 2), (2, 0, 0), (2, 2, 0), (3, 4, 5), (4, 2, 2)] {
                inputs.push(SkrInput { kind, a, b, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                SkrInput { kind: 0, a: 2, b: 0, c: 0, d: 0 },
                SkrInput { kind: 0, a: 16, b: 0, c: 0, d: 0 },
                SkrInput { kind: 1, a: 2, b: 4, c: 0, d: 0 },
                SkrInput { kind: 2, a: 4, b: 0, c: 0, d: 0 },
                SkrInput { kind: 5, a: 0, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=SKR_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(skr_input(g));
            }
        }
        _ => inputs.push(skr_input(g)),
    }
    inputs.truncate(SKR_MAX_INPUTS);
    SkrCase { inputs }
}

fn shrink_skr(c: &SkrCase, visitor: &mut dyn FnMut(SkrCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: SkrCase, visitor: &mut dyn FnMut(SkrCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(SkrCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_skr(c: &SkrCase, g: &mut Source) -> SkrCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = skr_input(g);
    } else if m.inputs.len() < SKR_MAX_INPUTS {
        m.inputs.push(skr_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the spflash_kernel_root slice, shrinker/mutator attached.
pub fn skr_gen() -> impl ephyra::Gen<Value = SkrCase> {
    gen_skr.with_shrink(shrink_skr).with_mutate(mutate_skr).boxed()
}

// ---- cogsbench_math_framing slice (A2-1364, ROCK-73) ----

/// Upper bound on cases per `CbmCase` (witness bundle needs 19 scenarios).
pub const CBM_MAX_INPUTS: usize = 19;
/// Number of curated argv variants (see `cogsbench_math_framing`).
pub const CBM_ARGV_N: usize = 35;
/// Number of curated TCP_PING payloads.
pub const CBM_TCP_N: usize = 8;
/// Number of curated stats value sequences.
pub const CBM_STAT_N: usize = 8;
/// Number of curated KEY=VALUE keys.
pub const CBM_KEYS_N: usize = 7;
/// Number of curated fixed string values.
pub const CBM_VALS_N: usize = 5;

/// One cogsbench core scenario. `kind` selects:
///   0 parse argv variant (a variant-idx 0..=34)
///   1 frame round-trip (a op 0..=255, b len 0..=65535)
///   2 TCP_PING payload variant (a payload-idx 0..=7)
///   3 stats sequence variant (a variant-idx 0..=7)
///   4 cb_kbps (a bytes, b ticks, both u64)
///   5 cb_ticks_to_ms (a ticks)
///   6 cb_utoa (a value u64, b cap 0..=64)
///   7 cb_kv (a key-idx, b value, c cap 0..=64, d off 0..=cap)
///   8 cb_kvs (a key-idx, b val-idx, c cap 0..=64, d off 0..=cap)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CbmInput {
    pub kind: u8,
    pub a: u64,
    pub b: u64,
    pub c: u64,
    pub d: u64,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CbmCase {
    pub inputs: Vec<CbmInput>,
}

impl CbmCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= CBM_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.a < CBM_ARGV_N as u64 && i.b == 0 && i.c == 0 && i.d == 0,
                1 => i.a <= 0xFF && i.b <= 0xFFFF && i.c == 0 && i.d == 0,
                2 => i.a < CBM_TCP_N as u64 && i.b == 0 && i.c == 0 && i.d == 0,
                3 => i.a < CBM_STAT_N as u64 && i.b == 0 && i.c == 0 && i.d == 0,
                4 => i.a <= u64::from(u32::MAX) && i.b <= u64::from(u32::MAX) && i.c == 0 && i.d == 0,
                5 => i.a <= u64::from(u32::MAX) && i.b == 0 && i.c == 0 && i.d == 0,
                6 => i.b <= 64 && i.c == 0 && i.d == 0,
                7 => i.a < CBM_KEYS_N as u64 && i.c <= 64 && i.d <= i.c,
                8 => {
                    i.a < CBM_KEYS_N as u64
                        && i.b < CBM_VALS_N as u64
                        && i.c <= 64
                        && i.d <= i.c
                }
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

/// One tripwire per mutation family in `cogsbench_math_framing::CBM_MUTATIONS`.
pub fn cbm_witness_inputs() -> Vec<CbmInput> {
    let raw: &[(u8, u64, u64, u64, u64)] = &[
        (0, 4, 0, 0, 0),         // tcpping default count
        (0, 6, 0, 0, 0),         // stream default bytes
        (0, 9, 0, 0, 0),         // all with -n
        (0, 10, 0, 0, 0),        // port > 65535
        (0, 14, 0, 0, 0),        // decimal wrap guard
        (0, 15, 0, 0, 0),        // non-digit rejection
        (0, 2, 0, 0, 0),         // fifo default bytes
        (1, 0xAB, 0x1234, 0, 0), // header lo/hi
        (2, 1, 0, 0, 0),         // 6-byte TCP_PING reply
        (2, 5, 0, 0, 0),         // rtt endianness
        (3, 2, 0, 0, 0),         // stats min
        (3, 1, 0, 0, 0),         // stats empty average
        (5, 60, 0, 0, 0),        // ticks -> ms
        (4, 0, 0, 0, 0),         // zero-tick guard
        (4, 0xFFFF_FFFF, 60, 0, 0), // byte clamp boundary
        (6, 123456, 4, 0, 0),    // utoa truncation
        (6, 100, 4, 0, 0),       // utoa digit order
        (7, 1, 12, 6, 0),        // kv exact fit + digit order
        (8, 1, 1, 6, 0),         // kvs exact fit + value order
    ];
    raw.iter()
        .map(|&(kind, a, b, c, d)| CbmInput { kind, a, b, c, d })
        .collect()
}

fn cbm_value(g: &mut Source) -> u64 {
    match g.int(0u32..8) {
        0 => 0,
        1 => 1,
        2 => g.int(2u64..=0xFFFF_FFFF),
        3 => u64::MAX,
        4 => u64::MAX - g.int(0u64..3),
        5 => g.int(0u64..=u64::from(u32::MAX)),
        6 => g.int(0u64..100_000),
        _ => g.int(0u64..=u64::from(u32::MAX)),
    }
}

fn cbm_input(g: &mut Source) -> CbmInput {
    let kind = g.int(0u8..=8);
    match kind {
        0 => CbmInput {
            kind,
            a: g.int(0u64..CBM_ARGV_N as u64),
            b: 0,
            c: 0,
            d: 0,
        },
        1 => CbmInput {
            kind,
            a: g.int(0u64..=0xFF),
            b: g.int(0u64..=0xFFFF),
            c: 0,
            d: 0,
        },
        2 => CbmInput {
            kind,
            a: g.int(0u64..CBM_TCP_N as u64),
            b: 0,
            c: 0,
            d: 0,
        },
        3 => CbmInput {
            kind,
            a: g.int(0u64..CBM_STAT_N as u64),
            b: 0,
            c: 0,
            d: 0,
        },
        4 => {
            let a = match g.int(0u32..8) {
                0 => 0,
                1 => 1,
                2 => g.int(2u64..=0x00FF_FFFF),
                3 => 0x00FF_FFFF,
                4 => 0x0100_0000,
                5 => 0xFFFF_FFFF,
                6 => u64::MAX - g.int(0u64..3),
                _ => g.int(0u64..=u32::MAX as u64),
            };
            let b = match g.int(0u32..6) {
                0 => 0,
                1 => 1,
                2 => 60,
                3 => 0x000F_FFFF,
                4 => g.int(0u64..=0x0010_0000),
                _ => g.int(0u64..=u32::MAX as u64),
            };
            CbmInput { kind, a, b, c: 0, d: 0 }
        }
        5 => {
            let a = match g.int(0u32..6) {
                0 => 0,
                1 => 1,
                2 => 60,
                3 => g.int(0u64..=100_000),
                4 => u32::MAX as u64,
                _ => g.int(0u64..=u32::MAX as u64),
            };
            CbmInput { kind, a, b: 0, c: 0, d: 0 }
        }
        6 => CbmInput {
            kind,
            a: cbm_value(g),
            b: g.int(0u64..=64),
            c: 0,
            d: 0,
        },
        7 => {
            let c = g.int(0u64..=64);
            CbmInput {
                kind,
                a: g.int(0u64..CBM_KEYS_N as u64),
                b: cbm_value(g),
                c,
                d: g.int(0u64..=c),
            }
        }
        _ => {
            let c = g.int(0u64..=64);
            CbmInput {
                kind,
                a: g.int(0u64..CBM_KEYS_N as u64),
                b: g.int(0u64..CBM_VALS_N as u64),
                c,
                d: g.int(0u64..=c),
            }
        }
    }
}

fn gen_cbm(g: &mut Source) -> CbmCase {
    let mut inputs: Vec<CbmInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = cbm_witness_inputs(),
        1 => {
            for kind in 0u8..=8 {
                inputs.push(cbm_input_of_kind(g, kind));
            }
        }
        2 => {
            inputs = vec![
                CbmInput { kind: 0, a: 1, b: 0, c: 0, d: 0 },
                CbmInput { kind: 1, a: 0x30, b: 0x0102, c: 0, d: 0 },
                CbmInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
                CbmInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
                CbmInput { kind: 4, a: 1_048_576, b: 60, c: 0, d: 0 },
                CbmInput { kind: 5, a: 1, b: 0, c: 0, d: 0 },
                CbmInput { kind: 6, a: 42, b: 8, c: 0, d: 0 },
                CbmInput { kind: 7, a: 0, b: 4, c: 16, d: 0 },
                CbmInput { kind: 8, a: 3, b: 0, c: 16, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=CBM_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(cbm_input(g));
            }
        }
        _ => inputs.push(cbm_input(g)),
    }
    inputs.truncate(CBM_MAX_INPUTS);
    CbmCase { inputs }
}

fn cbm_input_of_kind(g: &mut Source, kind: u8) -> CbmInput {
    match kind {
        0 => CbmInput { kind, a: g.int(0u64..CBM_ARGV_N as u64), b: 0, c: 0, d: 0 },
        1 => CbmInput { kind, a: g.int(0u64..=0xFF), b: g.int(0u64..=0xFFFF), c: 0, d: 0 },
        2 => CbmInput { kind, a: g.int(0u64..CBM_TCP_N as u64), b: 0, c: 0, d: 0 },
        3 => CbmInput { kind, a: g.int(0u64..CBM_STAT_N as u64), b: 0, c: 0, d: 0 },
        4 => CbmInput { kind, a: cbm_value(g), b: cbm_value(g), c: 0, d: 0 },
        5 => CbmInput { kind, a: g.int(0u64..=u32::MAX as u64), b: 0, c: 0, d: 0 },
        6 => CbmInput { kind, a: cbm_value(g), b: g.int(0u64..=64), c: 0, d: 0 },
        7 => {
            let c = g.int(0u64..=64);
            CbmInput { kind, a: g.int(0u64..CBM_KEYS_N as u64), b: cbm_value(g), c, d: g.int(0u64..=c) }
        }
        _ => {
            let c = g.int(0u64..=64);
            CbmInput { kind: 8, a: g.int(0u64..CBM_KEYS_N as u64), b: g.int(0u64..CBM_VALS_N as u64), c, d: g.int(0u64..=c) }
        }
    }
}

fn shrink_cbm(c: &CbmCase, visitor: &mut dyn FnMut(CbmCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: CbmCase, visitor: &mut dyn FnMut(CbmCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(CbmCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let old = v.inputs[i].clone();
            let pulled = match field {
                0 if old.a != 0 => { v.inputs[i].a = 0; true }
                1 if old.b != 0 => { v.inputs[i].b = 0; true }
                2 if old.c != 0 => { v.inputs[i].c = 0; true }
                3 if old.d != 0 => { v.inputs[i].d = 0; true }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_cbm(c: &CbmCase, g: &mut Source) -> CbmCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = cbm_input(g);
    } else if m.inputs.len() < CBM_MAX_INPUTS {
        m.inputs.push(cbm_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogsbench_math_framing slice, shrinker/mutator attached.
pub fn cbm_gen() -> impl ephyra::Gen<Value = CbmCase> {
    gen_cbm.with_shrink(shrink_cbm).with_mutate(mutate_cbm).boxed()
}

// ---- cogsctl_framing slice (A2-1363, ROCK-71) ----

/// Upper bound on cases per `CcfCase` (the witness bundle needs 36).
pub const CCF_MAX_INPUTS: usize = 44;

/// One cogsctl_framing scenario. `kind` selects:
///   0 WIFI_SCAN reply parse (a vector idx)
///   1 WIFI_JOIN/SAVE request build (a vector idx)
///   2 HASH request build (a len/cap idx)
///   3 NETINFO reply parse (a vector idx)
///   4 CARD_INFO reply parse (a vector idx)
///   5 TLS_INFO reply parse (a vector idx)
///   6 TIME/LOCALTIME reply parse (a vector idx)
///   7 format-time (a vector idx)
///   8 secret reader (a source/cap idx)
///   9 RSSI meter (a vector idx)
///  10 parse_uint/rand guard (a text idx)
///  11 framing round trip (a scenario idx)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CcfInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CcfCase {
    pub inputs: Vec<CcfInput>,
}

impl CcfCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= CCF_MAX_INPUTS
            && self.inputs.iter().all(|i| i.kind <= 11 && i.a < 20 && i.b == 0 && i.c == 0 && i.d == 0)
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn ccf_input(g: &mut Source) -> CcfInput {
    CcfInput {
        kind: g.int(0u8..=11),
        a: g.int(0u8..=19),
        b: 0,
        c: 0,
        d: 0,
    }
}

pub fn ccf_witness_inputs() -> Vec<CcfInput> {
    // One tripwire per mutation family (see cogsctl_framing::CCF_MUTATIONS).
    let raw: &[(u8, u8)] = &[
        (0, 1),
        (0, 2),
        (0, 4),
        (0, 7),
        (0, 8),
        (1, 3),
        (1, 7),
        (2, 2),
        (2, 4),
        (2, 5),
        (3, 0),
        (3, 3),
        (3, 4),
        (3, 5),
        (4, 1),
        (5, 1),
        (5, 2),
        (6, 2),
        (6, 3),
        (7, 4),
        (7, 5),
        (8, 3),
        (8, 4),
        (8, 5),
        (9, 1),
        (9, 10),
        (10, 6),
        (11, 0),
        (11, 2),
        (11, 5),
        (11, 6),
        (11, 11),
        (11, 12),
        (11, 13),
        (11, 15),
        (11, 18),
    ];
    raw.iter().map(|&(kind, a)| CcfInput { kind, a, b: 0, c: 0, d: 0 }).collect()
}

fn gen_ccf(g: &mut Source) -> CcfCase {
    let mut inputs: Vec<CcfInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = ccf_witness_inputs(),
        1 => {
            for (kind, a) in [
                (0u8, 1u8),
                (0, 2),
                (0, 8),
                (1, 3),
                (2, 2),
                (2, 4),
                (3, 0),
                (5, 1),
                (7, 4),
                (8, 3),
                (9, 10),
                (11, 0),
                (11, 6),
                (11, 11),
                (11, 15),
                (11, 18),
            ] {
                inputs.push(CcfInput { kind, a, b: 0, c: 0, d: 0 });
            }
        }
        2 => {
            inputs = vec![
                CcfInput { kind: 0, a: 3, b: 0, c: 0, d: 0 },
                CcfInput { kind: 1, a: 5, b: 0, c: 0, d: 0 },
                CcfInput { kind: 3, a: 4, b: 0, c: 0, d: 0 },
                CcfInput { kind: 5, a: 2, b: 0, c: 0, d: 0 },
                CcfInput { kind: 6, a: 0, b: 0, c: 0, d: 0 },
                CcfInput { kind: 8, a: 5, b: 0, c: 0, d: 0 },
                CcfInput { kind: 10, a: 6, b: 0, c: 0, d: 0 },
                CcfInput { kind: 11, a: 5, b: 0, c: 0, d: 0 },
                CcfInput { kind: 11, a: 13, b: 0, c: 0, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=CCF_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(ccf_input(g));
            }
        }
        _ => inputs.push(ccf_input(g)),
    }
    inputs.truncate(CCF_MAX_INPUTS);
    CcfCase { inputs }
}

fn shrink_ccf(c: &CcfCase, visitor: &mut dyn FnMut(CcfCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: CcfCase, visitor: &mut dyn FnMut(CcfCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(CcfCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        let mut inp = c.inputs.clone();
        if inp[i].a > 0 {
            inp[i].a -= 1;
            try_visit(CcfCase { inputs: inp }, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_ccf(c: &CcfCase, g: &mut Source) -> CcfCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = ccf_input(g);
    } else if m.inputs.len() < CCF_MAX_INPUTS {
        m.inputs.push(ccf_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogsctl_framing slice, shrinker/mutator attached.
pub fn ccf_gen() -> impl ephyra::Gen<Value = CcfCase> {
    gen_ccf.with_shrink(shrink_ccf).with_mutate(mutate_ccf).boxed()
}

// ---- cogs_timesync_rtc slice (A2-1367, ROCK-74) ----

/// Upper bound on cases per `CtCase` (witness bundle needs 25 scenarios).
pub const CT_MAX_INPUTS: usize = 25;

/// One `cogs_time.h` core scenario. `kind` selects:
///   0 `cogs_le32` (raw bytes)
///   1 `cogs_frame_at` (pos, raw bytes)
///   2 `cogs_time_payload` (raw bytes)
///   3 `cogs_prefs_tz` (raw bytes)
///   4 `cogs_localtime_payload` (tz minutes, raw bytes)
///   5 `cogs_choose_time` (tz, tflag/lflag present flags, time/local bytes)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CtInput {
    pub kind: u8,
    pub pos: u64,
    pub tz: i64,
    pub tflag: u8,
    pub lflag: u8,
    pub bytes: Vec<u8>,
    pub local: Vec<u8>,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CtCase {
    pub inputs: Vec<CtInput>,
}

impl CtCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= CT_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                i.bytes.len() <= 64
                    && i.local.len() <= 64
                    && (-100_000..=100_000).contains(&i.tz)
                    && i.tflag <= 1
                    && i.lflag <= 1
                    && match i.kind {
                        0 | 2 | 3 | 4 | 5 => true,
                        1 => i.pos <= i.bytes.len() as u64 + 1,
                        _ => false,
                    }
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 7
            + self
                .inputs
                .iter()
                .map(|i| {
                    i.bytes.len() as u64
                        + i.local.len() as u64
                        + (i.tz.unsigned_abs() % 1_000_000)
                })
                .sum::<u64>()
    }
}

fn ct_le(v: u64) -> Vec<u8> {
    v.to_le_bytes()[..4].to_vec()
}

/// One tripwire per mutation family in `cogs_timesync_rtc::CT_MUTATIONS`.
pub fn ct_witness_inputs() -> Vec<CtInput> {
    let epoch = 2_082_844_800u64;
    let umax = 4_102_444_800u64;
    let mk = |kind: u8, pos: u64, tz: i64, tflag: u8, lflag: u8, bytes: Vec<u8>, local: Vec<u8>| CtInput {
        kind,
        pos,
        tz,
        tflag,
        lflag,
        bytes,
        local,
    };
    let local_at = |secs: u64| {
        let mut b = vec![0x01u8, 0x00];
        b.extend(ct_le(secs));
        b
    };
    vec![
        // Le32HiShift: the high byte must matter.
        mk(0, 0, 0, 0, 0, vec![0x11, 0x22, 0x33, 0x44], vec![]),
        // FrameHdrGuard: exactly the 3-byte header, len 0 -> Ok.
        mk(1, 0, 0, 0, 0, vec![0x85, 0x00, 0x00], vec![]),
        // FrameTruncOff: exactly 3+len bytes -> Ok.
        mk(1, 0, 0, 0, 0, vec![0x85, 0x01, 0x00, 0xAA], vec![]),
        // FramePosOff: the cursor advances by 3+len.
        mk(1, 0, 0, 0, 0, vec![0x80, 0x02, 0x00, 0xAA, 0xBB], vec![]),
        // FrameMaxAccept: len 2049 > 2048 -> Malformed.
        mk(1, 0, 0, 0, 0, vec![0x85, 0x01, 0x08], vec![]),
        // FrameHiLoSwap: len_lo 1, len_hi 0 -> len 1.
        mk(1, 0, 0, 0, 0, vec![0x85, 0x01, 0x00, 0xAA], vec![]),
        // TimeLenShort: 3 bytes, nonzero value -> None.
        mk(2, 0, 0, 0, 0, vec![0x01, 0x00, 0x00], vec![]),
        // TimeZeroAccept: zero -> None.
        mk(2, 0, 0, 0, 0, vec![0x00, 0x00, 0x00, 0x00], vec![]),
        // TimeMaxAccept: max+1 -> None.
        mk(2, 0, 0, 0, 0, ct_le(umax + 1), vec![]),
        // PrefsLenShort: 4 bytes -> None.
        mk(3, 0, 0, 0, 0, vec![0x00, 0x00, 0x00, 0x0A], vec![]),
        // PrefsResultSkip: result byte != 0 -> None.
        mk(3, 0, 0, 0, 0, vec![0x01, 0x00, 0x00, 0x00, 0x00], vec![]),
        // PrefsSignOff: 0xFF80 -> -128.
        mk(3, 0, 0, 0, 0, vec![0x00, 0x00, 0x00, 0x80, 0xFF], vec![]),
        // PrefsRangeLo: -961 -> None.
        mk(3, 0, 0, 0, 0, vec![0x00, 0x00, 0x00, 0x3F, 0xFC], vec![]),
        // PrefsRangeHi: 961 -> None.
        mk(3, 0, 0, 0, 0, vec![0x00, 0x00, 0x00, 0xC1, 0x03], vec![]),
        // LocalValidSkip: valid:0 -> None.
        mk(4, 0, 0, 0, 0, {
            let mut b = vec![0x00u8, 0x00];
            b.extend(ct_le(epoch + 100));
            b
        }, vec![]),
        // LocalLenShort: 5 bytes -> None.
        mk(4, 0, 0, 0, 0, local_at(epoch + 50)[..5].to_vec(), vec![]),
        // LocalEpochOff: secs == epoch -> u 0.
        mk(4, 0, 0, 0, 0, local_at(epoch), vec![]),
        // LocalEpochBump: secs == epoch+10 -> u 10.
        mk(4, 0, 0, 0, 0, local_at(epoch + 10), vec![]),
        // LocalOffSignSwap: tz +60, base 7200 -> u 3600.
        mk(4, 0, 60, 0, 0, local_at(epoch + 7200), vec![]),
        // LocalNegOffSign: tz -60, base 100 -> u 3700.
        mk(4, 0, -60, 0, 0, local_at(epoch + 100), vec![]),
        // ChooseTimeInvert: time valid, local absent -> time.
        mk(5, 0, 0, 1, 0, ct_le(1234), vec![]),
        // ChooseLocalInvert: time absent, local valid -> local.
        mk(5, 0, 0, 0, 1, vec![], local_at(epoch + 100)),
        // ChooseTzZero: local must use the tz.
        mk(5, 0, 60, 0, 1, vec![], local_at(epoch + 7200)),
        // ChooseNoClockAccept: both absent -> None.
        mk(5, 0, 0, 0, 0, vec![], vec![]),
        // ChooseOrderSwap: a valid TIME must win over a different local.
        mk(5, 0, 0, 1, 1, ct_le(555), local_at(epoch + 100)),
    ]
}

fn ct_bytes(g: &mut Source) -> Vec<u8> {
    let n = g.int(0usize..=10);
    (0..n).map(|_| g.int(0u8..=255)).collect()
}

fn ct_tz(g: &mut Source) -> i64 {
    match g.int(0u32..10) {
        0 => 0,
        1 => 60,
        2 => -60,
        3 => 960,
        4 => -960,
        5 => 1,
        6 => -1,
        7 => 480,
        8 => -480,
        _ => (g.int(0u64..=200_000) as i64) - 100_000,
    }
}

fn ct_input_of_kind(g: &mut Source, kind: u8) -> CtInput {
    match kind {
        0 | 2 | 3 => CtInput {
            kind,
            pos: 0,
            tz: 0,
            tflag: 0,
            lflag: 0,
            bytes: ct_bytes(g),
            local: vec![],
        },
        1 => {
            let bytes = ct_bytes(g);
            CtInput {
                kind,
                pos: g.int(0u64..=bytes.len() as u64 + 1),
                tz: 0,
                tflag: 0,
                lflag: 0,
                bytes,
                local: vec![],
            }
        }
        4 => CtInput {
            kind,
            pos: 0,
            tz: ct_tz(g),
            tflag: 0,
            lflag: 0,
            bytes: ct_bytes(g),
            local: vec![],
        },
        _ => CtInput {
            kind,
            pos: 0,
            tz: ct_tz(g),
            tflag: g.int(0u8..=1),
            lflag: g.int(0u8..=1),
            bytes: ct_bytes(g),
            local: ct_bytes(g),
        },
    }
}

fn ct_input(g: &mut Source) -> CtInput {
    let kind = g.int(0u8..=5);
    ct_input_of_kind(g, kind)
}

fn gen_ct(g: &mut Source) -> CtCase {
    let mut inputs: Vec<CtInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = ct_witness_inputs(),
        1 => {
            for kind in 0u8..=5 {
                inputs.push(ct_input_of_kind(g, kind));
            }
        }
        2 => {
            inputs = vec![
                ct_input_of_kind(g, 1),
                ct_input_of_kind(g, 4),
                ct_input_of_kind(g, 5),
            ];
        }
        3 => {
            let n = g.int(2usize..=CT_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(ct_input(g));
            }
        }
        _ => inputs.push(ct_input(g)),
    }
    inputs.truncate(CT_MAX_INPUTS);
    CtCase { inputs }
}

fn shrink_ct(c: &CtCase, visitor: &mut dyn FnMut(CtCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: CtCase, visitor: &mut dyn FnMut(CtCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(CtCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        if c.inputs[i].tz != 0 {
            let mut v = c.clone();
            v.inputs[i].tz = 0;
            try_visit(v, visitor)?;
        }
        if !c.inputs[i].local.is_empty() {
            let mut v = c.clone();
            v.inputs[i].local.clear();
            try_visit(v, visitor)?;
        }
        if !c.inputs[i].bytes.is_empty() {
            let mut v = c.clone();
            v.inputs[i].bytes.pop();
            try_visit(v, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_ct(c: &CtCase, g: &mut Source) -> CtCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = ct_input(g);
    } else if m.inputs.len() < CT_MAX_INPUTS {
        m.inputs.push(ct_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogs_timesync_rtc slice, shrinker/mutator attached.
pub fn ct_gen() -> impl ephyra::Gen<Value = CtCase> {
    gen_ct.with_shrink(shrink_ct).with_mutate(mutate_ct).boxed()
}

// ---- a2hud_progress slice (A2-1369, ROCK-72) ----

/// Upper bound on cases per `AhpCase` (the witness bundle needs 22).
pub const AHP_MAX_INPUTS: usize = 24;

/// One a2hud_progress scenario. `kind` selects:
///   0 bench status line: a = last_cmd, b = boot | ok<<8 | via<<9,
///     c = last_run_addr, d = last_a
///   1 bench counters:    a | b<<16 = n_cmds, c = n_bad, d = n_repeat
///   2 bench spinner:     a = spin_ctr start, b = calls (0..=128)
///   3 flash hud_format:  a = unit, b = written, c = blocks
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AhpInput {
    pub kind: u8,
    pub a: u16,
    pub b: u16,
    pub c: u16,
    pub d: u16,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AhpCase {
    pub inputs: Vec<AhpInput>,
}

impl AhpCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= AHP_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.a <= 0xFF && (i.b & 0xFF) <= 9 && i.c <= 0xFFFF && i.d <= 0xFF,
                1 => true,
                2 => i.a <= 0xFF && i.b <= 128 && i.c == 0 && i.d == 0,
                3 => i.a <= 0xFF && i.d == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 8
            + self
                .inputs
                .iter()
                .map(|i| i.a as u64 + i.b as u64 + i.c as u64 + i.d as u64)
                .sum::<u64>()
    }
}

fn ahp_input(g: &mut Source) -> AhpInput {
    match g.int(0u32..4) {
        0 => {
            let cmd = match g.int(0u32..10) {
                0 => 0x20u16,
                1 => 0x22,
                2 => 0x24,
                3 => 0x26,
                4 => 0x28,
                5 => 0x2A,
                6 => 0x2C,
                7 => 0x2E,
                8 => 0x30,
                _ => g.int(0x21u16..=0x3F),
            };
            let boot = g.int(0u16..=9);
            let ok = g.int(0u16..=1);
            let via = g.int(0u16..=1);
            let run_addr = g.int(0u16..=0xFFFF);
            let last_a = g.int(0u16..=0xFF);
            AhpInput { kind: 0, a: cmd, b: boot | (ok << 8) | (via << 9), c: run_addr, d: last_a }
        }
        1 => {
            let lo = g.int(0u16..=0xFFFF);
            let hi = match g.int(0u32..4) {
                0 => 0,
                1 => 1,
                _ => g.int(0u16..=0xFFFF),
            };
            let nbad = g.int(0u16..=0xFFFF);
            let nrep = g.int(0u16..=0xFFFF);
            AhpInput { kind: 1, a: lo, b: hi, c: nbad, d: nrep }
        }
        2 => {
            let start = g.int(0u16..=0xFF);
            let calls = g.int(0u16..=48);
            AhpInput { kind: 2, a: start, b: calls, c: 0, d: 0 }
        }
        _ => {
            let unit = if g.bool_with(0.3) { g.int(10u16..=35) } else { g.int(0u16..=9) };
            let written = g.int(0u16..=0xFFFF);
            let blocks = match g.int(0u32..4) {
                0 => 0,
                1 => written,
                _ => g.int(0u16..=0xFFFF),
            };
            AhpInput { kind: 3, a: unit, b: written, c: blocks, d: 0 }
        }
    }
}

/// One tripwire per mutation family (see
/// `a2hud_progress::AHP_MUTATIONS`); every input is part of the witness.
pub fn ahp_witness_inputs() -> Vec<AhpInput> {
    let mk = |kind, a, b, c, d| AhpInput { kind, a, b, c, d };
    vec![
        mk(0, 0x20, 0x001, 0, 0),            // PING ok UDP
        mk(0, 0x22, 0x001, 0, 0),            // INFO
        mk(0, 0x24, 0x001, 0, 0),            // PEEK
        mk(0, 0x26, 0x001, 0, 0),            // POKE
        mk(0, 0x28, 0x001, 0xABCD, 0x5A),    // RUN $ABCD A=$5A (hex A-F)
        mk(0, 0x2A, 0x001, 0, 0),            // OUTPUT
        mk(0, 0x2C, 0x001, 0, 0),            // CHAIN
        mk(0, 0x2E, 0x001, 0, 0),            // REBOOT
        mk(0, 0x30, 0x004, 0, 0),            // BOOT 4
        mk(0, 0x21, 0x301, 0, 0),            // unknown label + ok + via serial
        mk(0, 0x20, 0x000, 0, 0),            // refused
        mk(1, 0x5678, 0x1234, 10000, 0xFFFF), // n_cmds=0x12345678, n_bad=10000
        mk(1, 0xCA00, 0x3B9A, 0, 0),         // n_cmds=1000000000
        mk(2, 0, 48, 0, 0),                  // spinner: 48 calls from 0
        mk(3, 4, 8192, 32768, 0),            // FLASH U4 08192/32768 025%
        mk(3, 12, 0, 0, 0),                  // FLASH UC 00000/00000 000%
        mk(3, 9, 5, 5, 0),                   // FLASH U9 00005/00005 100%
        mk(3, 2, 10000, 20000, 0),           // 10000 place, 50%
        mk(3, 5, 65535, 1, 0),               // clamp 100
        mk(3, 1, 1, 3, 0),                   // 33%
        mk(3, 35, 9999, 10000, 0),           // unit 'Z'
        mk(3, 0, 32768, 32768, 0),           // 100%
    ]
}

fn gen_ahp(g: &mut Source) -> AhpCase {
    let mut inputs: Vec<AhpInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = ahp_witness_inputs(),
        1 => {
            for (kind, a, b, c, d) in [
                (0u8, 0x28u16, 0x001u16, 0xABCDu16, 0x5Au16),
                (0, 0x30, 0x004, 0, 0),
                (0, 0x21, 0x301, 0, 0),
                (1, 0x5678, 0x1234, 10000, 0xFFFF),
                (2, 0, 48, 0, 0),
                (3, 4, 8192, 32768, 0),
                (3, 12, 0, 0, 0),
                (3, 9, 5, 5, 0),
                (3, 5, 65535, 1, 0),
            ] {
                inputs.push(AhpInput { kind, a, b, c, d });
            }
        }
        2 => {
            inputs = vec![
                AhpInput { kind: 0, a: 0x20, b: 0x001, c: 0, d: 0 },
                AhpInput { kind: 0, a: 0x20, b: 0x000, c: 0, d: 0 },
                AhpInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
                AhpInput { kind: 2, a: 0, b: 32, c: 0, d: 0 },
                AhpInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
                AhpInput { kind: 3, a: 1, b: 1, c: 3, d: 0 },
                AhpInput { kind: 3, a: 255, b: 65535, c: 1, d: 0 },
            ];
        }
        3 => {
            let n = g.int(2usize..=AHP_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(ahp_input(g));
            }
        }
        _ => inputs.push(ahp_input(g)),
    }
    inputs.truncate(AHP_MAX_INPUTS);
    AhpCase { inputs }
}

fn shrink_ahp(c: &AhpCase, visitor: &mut dyn FnMut(AhpCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: AhpCase, visitor: &mut dyn FnMut(AhpCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(AhpCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4 {
            let mut inputs = c.inputs.clone();
            let v = match field {
                0 => &mut inputs[i].a,
                1 => &mut inputs[i].b,
                2 => &mut inputs[i].c,
                _ => &mut inputs[i].d,
            };
            if *v > 0 {
                // Halve rather than decrement so a 16-bit field settles
                // inside the shrinker's step budget.
                *v = if *v >= 2 { *v / 2 } else { 0 };
                try_visit(AhpCase { inputs }, visitor)?;
            }
        }
    }
    ControlFlow::Continue(())
}

fn mutate_ahp(c: &AhpCase, g: &mut Source) -> AhpCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = ahp_input(g);
    } else if m.inputs.len() < AHP_MAX_INPUTS {
        m.inputs.push(ahp_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2hud_progress slice, shrinker/mutator attached.
pub fn ahp_gen() -> impl ephyra::Gen<Value = AhpCase> {
    gen_ahp.with_shrink(shrink_ahp).with_mutate(mutate_ahp).boxed()
}

// ---- cogs_drv_fifo slice (A2-1371, ROCK-76) ----

/// Upper bound on cases per `CdfCase` (the witness bundle needs one
/// scenario per mutation family plus the bounds/length tripwires).
pub const CDF_MAX_INPUTS: usize = 32;

/// One `cogs.drv` scenario. `kind` selects:
///   0 slot register map (`p0` = slot 1..7)
///   1 `bufcheck` (`p0` = ptr, `p1` = len)
///   2 the `op_command` length gate (`p0` = len)
///   3 entry dispatch (`p0` present, `p1` dirty, `p2` op, `p3` budget,
///     `p4` sync_dead)
///   4 transact (`p0` present, `p1` dirty, `p2` op, `p3` expect,
///     `p4` txlen, `p5` txfull_after, `p6` events|ghost<<7,
///     `p7` reply_op, `p8` reply_len, `p9` budget|rxcap<<8)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CdfInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
    pub p8: u32,
    pub p9: u32,
}

impl CdfInput {
    fn p(slot: u32) -> CdfInput {
        CdfInput { kind: 0, p0: slot, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0, p8: 0, p9: 0 }
    }
    fn b(ptr: u32, len: u32) -> CdfInput {
        CdfInput { kind: 1, p0: ptr, p1: len, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0, p8: 0, p9: 0 }
    }
    fn l(len: u32) -> CdfInput {
        CdfInput { kind: 2, p0: len, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0, p8: 0, p9: 0 }
    }
    fn e(present: u32, dirty: u32, op: u32, budget: u32, sync_dead: u32) -> CdfInput {
        CdfInput { kind: 3, p0: present, p1: dirty, p2: op, p3: budget, p4: sync_dead, p5: 0, p6: 0, p7: 0, p8: 0, p9: 0 }
    }
    #[allow(clippy::too_many_arguments)]
    fn t(present: u32, dirty: u32, op: u32, expect: u32, txlen: u32, txfull: u32, events_ghost: u32, reply_op: u32, reply_len: u32, budget_rxcap: u32) -> CdfInput {
        CdfInput { kind: 4, p0: present, p1: dirty, p2: op, p3: expect, p4: txlen, p5: txfull, p6: events_ghost, p7: reply_op, p8: reply_len, p9: budget_rxcap }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CdfCase {
    pub inputs: Vec<CdfInput>,
}

impl CdfCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= CDF_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => (1..=7).contains(&i.p0),
                1 => i.p0 <= 0xFFFF && i.p1 <= 0xFFFF,
                2 => i.p0 <= 0xFFFF,
                3 => i.p0 <= 1 && i.p1 <= 1 && i.p2 <= 6 && i.p3 <= 255 && i.p4 <= 1,
                4 => {
                    i.p0 <= 1
                        && i.p1 <= 1
                        && i.p2 <= 255
                        && i.p3 <= 255
                        && i.p4 <= 2048
                        && i.p5 <= 255
                        && i.p6 <= 255
                        && i.p7 <= 255
                        && i.p8 <= 2048
                        && (i.p9 >> 8) <= 2048
                }
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 10
            + self
                .inputs
                .iter()
                .map(|i| {
                    ((i.p0 % 64) + (i.p1 % 64) + (i.p2 % 64) + (i.p3 % 64) + (i.p4 % 64)
                        + (i.p5 % 64) + (i.p6 % 64) + (i.p7 % 64) + (i.p8 % 64) + (i.p9 % 64)) as u64
                })
                .sum::<u64>()
    }
}

/// One tripwire per `cogs_drv_fifo::CDF_MUTATIONS` family.
pub fn cdf_witness_inputs() -> Vec<CdfInput> {
    vec![
        // PioBaseLow / PioSyncOff: the register map itself.
        CdfInput::p(6),
        // BoundHighC100: $C000 is not main memory.
        CdfInput::b(0xC000, 0),
        // BoundCarryOff: the end address must not carry out.
        CdfInput::b(0xBFFF, 0xFF01),
        // BoundLow0100: $0100 is not loadable memory here.
        CdfInput::b(0x0100, 0),
        // LenGate2049: one byte past the send bound.
        CdfInput::l(2049),
        // TxFrameMask / LenHiLoSwap / HeaderLenLoHi: a clean 4-byte echo.
        CdfInput::t(1, 0, 0x30, 0xB0, 4, 255, 0, 0xB0, 4, 1 | (8 << 8)),
        // ResyncCtrlMissing / PioSyncOff / ResyncNoClear: the dirty gate.
        CdfInput::t(1, 1, 0x30, 0xB0, 4, 255, 0, 0xB0, 4, 1 | (8 << 8)),
        // AbsentIgnored.
        CdfInput::e(0, 0, 1, 1, 0),
        // BadopAccepts5.
        CdfInput::e(1, 0, 5, 1, 0),
        // PingExpectC0.
        CdfInput::e(1, 0, 0, 1, 0),
        // ResyncDeadAccept: SYNC never moves.
        CdfInput::e(1, 0, 3, 1, 1),
        // ResyncNoClear via the entry gate.
        CdfInput::e(1, 1, 0, 1, 0),
        // StatusAlwaysReady: no frame pending, poll must not read one.
        CdfInput::e(1, 0, 2, 1, 0),
        // STATUS from operation 4.
        CdfInput::e(1, 0, 4, 1, 0),
        // TimeoutKeepsClean / RxWaitMask: a mute card.
        CdfInput::t(1, 0, 0x30, 0xB0, 0, 255, 0, 0, 0, 1 | (0 << 8)),
        // TxFullAsTimeout: the card never accepts a byte.
        CdfInput::t(1, 0, 0x30, 0xB0, 0, 0, 0, 0, 0, 1 | (0 << 8)),
        // TxPageMask: a 300-byte command crosses the page loop.
        CdfInput::t(1, 0, 0x30, 0xB0, 300, 255, 0, 0xB0, 4, 1 | (8 << 8)),
        // ErrorFfAsEvent / ErrorRlenKeeps: socket $FF cards us off.
        CdfInput::t(1, 0, 0x30, 0xB0, 4, 255, 3, 0, 0, 1 | (0 << 8)),
        // EventBound254: 255 events is the timeout.
        CdfInput::t(1, 0, 0x30, 0xB0, 4, 255, 5, 0, 0, 1 | (0 << 8)),
        // A socket error is consumed, then the reply must still match.
        CdfInput::t(1, 0, 0x30, 0xB0, 4, 255, 2, 0xB0, 4, 1 | (8 << 8)),
        // AvailHiFirst / TruncMissed / SplitNoDrop: a 300-byte reply.
        CdfInput::t(1, 0, 0x30, 0xB0, 4, 255, 0, 0xB0, 300, 1 | (8 << 8)),
        // SplitStoreMax / AvailNoClamp: 2048 bytes into a 64-byte buffer.
        CdfInput::t(1, 0, 0x30, 0xB0, 4, 255, 0, 0xB0, 2048, 1 | (64 << 8)),
        // A zero-length reply is a legal frame.
        CdfInput::t(1, 0, 0x30, 0xB0, 4, 255, 0, 0xB0, 0, 1 | (8 << 8)),
        // An unexpected frame is skipped by its length.
        CdfInput::t(1, 0, 0x30, 0xB0, 4, 255, 0, 0x94, 0, 1 | (0 << 8)),
        // A 1500-byte event is drained.
        CdfInput::t(1, 0, 0x30, 0xB0, 4, 255, 4, 0, 0, 1 | (0 << 8)),
        // The maximum command and reply lengths.
        CdfInput::t(1, 0, 0x30, 0xB0, 2048, 255, 0, 0xB0, 2048, 1 | (64 << 8)),
        // Ghost: STATUS ready while RXLO/RXHI read 0 -> available gives up.
        CdfInput::t(1, 0, 0x30, 0xB0, 0, 255, 128, 0xB0, 4, 1 | (8 << 8)),
        // Ghost + mute: empty pops up to the 255-event bound.
        CdfInput::t(1, 0, 0, 0, 0, 255, 128, 0, 0, 1 | (0 << 8)),
        // A dirty command through the entry gate.
        CdfInput::e(1, 1, 1, 1, 0),
        // Bounds sanity pair around the floor.
        CdfInput::b(0x1FFF, 1),
        CdfInput::b(0x2000, 0),
    ]
}

fn cdf_ptr(g: &mut Source) -> u32 {
    match g.int(0u32..14) {
        0 => 0,
        1 => 1,
        2 => 0x0100,
        3 => 0x01FF,
        4 => 0x0200,
        5 => 0x0201,
        6 => 0x3000,
        7 => 0xBFFE,
        8 => 0xBFFF,
        9 => 0xC000,
        10 => 0xC080,
        11 => 0xFFFF,
        12 => g.int(0u32..=0xFFFF),
        _ => g.int(0u32..=0xFFFF),
    }
}

fn cdf_len16(g: &mut Source) -> u32 {
    match g.int(0u32..12) {
        0 => 0,
        1 => 1,
        2 => 2,
        3 => 0x00FF,
        4 => 0x0100,
        5 => 0x01FF,
        6 => 0x2000,
        7 => 0x7FFF,
        8 => 0x8000,
        9 => 0xBFFF,
        10 => 0xFFFF,
        _ => g.int(0u32..=0xFFFF),
    }
}

fn cdf_len(g: &mut Source) -> u32 {
    match g.int(0u32..10) {
        0 => 0,
        1 => 1,
        2 => 2,
        3 => 2047,
        4 => 2048,
        5 => 2049,
        6 => 2050,
        7 => 0x0B00,
        8 => 0xFFFF,
        _ => g.int(0u32..=0xFFFF),
    }
}

fn cdf_txlen(g: &mut Source) -> u32 {
    match g.int(0u32..12) {
        0 => 0,
        1 => 1,
        2 => 2,
        3 => 3,
        4 => 255,
        5 => 256,
        6 => 257,
        7 => 300,
        8 => 511,
        9 => 512,
        10 => 2048,
        _ => g.int(0u32..=2048),
    }
}

fn cdf_reply_len(g: &mut Source) -> u32 {
    match g.int(0u32..11) {
        0 => 0,
        1 => 1,
        2 => 2,
        3 => 3,
        4 => 4,
        5 => 255,
        6 => 256,
        7 => 300,
        8 => 1500,
        9 => 2048,
        _ => g.int(0u32..=2048),
    }
}

fn cdf_input_of_kind(g: &mut Source, kind: u8) -> CdfInput {
    match kind {
        0 => CdfInput::p(g.int(1u32..=7)),
        1 => {
            let ptr = cdf_ptr(g);
            let len = cdf_len16(g);
            CdfInput::b(ptr, len)
        }
        2 => CdfInput::l(cdf_len(g)),
        3 => {
            let present = g.int(0u32..=1);
            let dirty = g.int(0u32..=1);
            let op = g.int(0u32..=6);
            let budget = g.int(0u32..=2);
            let sync_dead = g.int(0u32..=1);
            CdfInput::e(present, dirty, op, budget, sync_dead)
        }
        _ => {
            let events = match g.int(0u32..8) {
                0 => 0,
                1 => 1,
                2 => 2,
                3 => 3,
                4 => 4,
                5 => 5,
                6 => 0,
                _ => g.int(0u32..=5),
            };
            let ghost = g.int(0u32..=1);
            let budget = g.int(0u32..=2);
            let rxcap = match g.int(0u32..8) {
                0 => 0,
                1 => 1,
                2 => 2,
                3 => 4,
                4 => 64,
                5 => 300,
                6 => 2048,
                _ => g.int(0u32..=2048),
            };
            let reply_op = match g.int(0u32..8) {
                0 => 0,
                1 => 0xB0,
                2 => 0x94,
                3 => 0x93,
                4 => 0xB1,
                5 => 0x30,
                6 => 0xFF,
                _ => g.int(0u32..=255),
            };
            let txfull = match g.int(0u32..6) {
                0 => 0,
                1 => 1,
                2 => 3,
                3 => 255,
                4 => 259,
                _ => g.int(0u32..=255),
            };
            let present = g.int(0u32..=1);
            let dirty = g.int(0u32..=1);
            let op = g.int(0u32..=4);
            let expect = match g.int(0u32..4) {
                0 => 0,
                1 => 0xB0,
                2 => 0x80,
                _ => g.int(0u32..=255),
            };
            let txlen = cdf_txlen(g);
            let reply_len = cdf_reply_len(g);
            CdfInput::t(
                present,
                dirty,
                op,
                expect,
                txlen,
                txfull,
                events | (ghost << 7),
                reply_op,
                reply_len,
                budget | (rxcap << 8),
            )
        }
    }
}

fn cdf_input(g: &mut Source) -> CdfInput {
    let kind = g.int(0u8..=4);
    cdf_input_of_kind(g, kind)
}

fn gen_cdf(g: &mut Source) -> CdfCase {
    let mut inputs: Vec<CdfInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = cdf_witness_inputs(),
        1 => {
            for kind in 0u8..=4 {
                inputs.push(cdf_input_of_kind(g, kind));
            }
        }
        2 => {
            inputs = vec![
                cdf_input_of_kind(g, 4),
                cdf_input_of_kind(g, 3),
                cdf_input_of_kind(g, 4),
            ];
        }
        3 => {
            let n = g.int(2usize..=CDF_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(cdf_input(g));
            }
        }
        _ => inputs.push(cdf_input(g)),
    }
    inputs.truncate(CDF_MAX_INPUTS);
    CdfCase { inputs }
}

fn shrink_cdf(c: &CdfCase, visitor: &mut dyn FnMut(CdfCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: CdfCase, visitor: &mut dyn FnMut(CdfCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(CdfCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..10usize {
            let v = c.inputs[i].clone();
            let old = match field {
                0 => v.p0,
                1 => v.p1,
                2 => v.p2,
                3 => v.p3,
                4 => v.p4,
                5 => v.p5,
                6 => v.p6,
                7 => v.p7,
                8 => v.p8,
                _ => v.p9,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                3 => cand.inputs[i].p3 = 0,
                4 => cand.inputs[i].p4 = 0,
                5 => cand.inputs[i].p5 = 0,
                6 => cand.inputs[i].p6 = 0,
                7 => cand.inputs[i].p7 = 0,
                8 => cand.inputs[i].p8 = 0,
                _ => cand.inputs[i].p9 = 0,
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_cdf(c: &CdfCase, g: &mut Source) -> CdfCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = cdf_input(g);
    } else if m.inputs.len() < CDF_MAX_INPUTS {
        m.inputs.push(cdf_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogs_drv_fifo slice, shrinker/mutator attached.
pub fn cdf_gen() -> impl ephyra::Gen<Value = CdfCase> {
    gen_cdf.with_shrink(shrink_cdf).with_mutate(mutate_cdf).boxed()
}

// ---- lsslot_hw_ids slice (A2-1375) ----

/// Upper bound on inputs per `LhiCase`.
pub const LHI_MAX_INPUTS: usize = 8;

/// One A2-1373 lsslot case. `kind` selects the sub-contract and the four
/// payload bytes carry that contract's inputs:
///   0 cogs: a = sample count (0..=8), b = VERSION, c = STATUS, d = flags
///           (1 a bad first ID, 2 a VERSION that moves, 4 STATUS $FF at 0,
///           8 a stray ID at the middle, 16 NULL sample pointers, 32 a
///           stray ID at the end)
///   1 page: a = page seed, b = feature (0 raw, 1 "A2Pico", 2 "A2retro",
///           3 "A2Pic", 4 CRC $B67E solved, 5 the bench softSP page,
///           6 "a2pico", 7 a flipped tag byte, 8 a flipped CRC page, 9 an
///           overlapping "SoftSSoftSP" page), c = tag offset, d = delta
///   2 aux:  a = SYS_KSTAT banks_total
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct LhiInput {
    pub kind: u8,
    pub a: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct LhiCase {
    pub inputs: Vec<LhiInput>,
}

impl LhiCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= LHI_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.a <= 8,
                1 => i.b <= 9,
                2 => true,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 5
    }
}

fn lhi_cogs_input(g: &mut Source) -> LhiInput {
    LhiInput {
        kind: 0,
        a: g.int(0u8..=8),
        b: *g.pick(&[0u8, 1, 4, 0x7F, 0xA2, 0xFF]),
        c: *g.pick(&[0u8, 0x00, 0x50, 0x7F, 0xFF]),
        d: g.int(0u8..=63),
    }
}

fn lhi_page_input(g: &mut Source) -> LhiInput {
    LhiInput {
        kind: 1,
        a: g.int(0u8..=255),
        b: g.int(0u8..=9),
        c: *g.pick(&[0u8, 8, 0x20, 0x40, 0xF0, 0xF8, 249, 250]),
        d: *g.pick(&[0u8, 1, 0x55, 0xA5, 0xFF]),
    }
}

fn lhi_aux_input(g: &mut Source) -> LhiInput {
    LhiInput {
        kind: 2,
        a: *g.pick(&[0u8, 1, 2, 3, 4, 8, 16, 63, 64, 65, 128, 255]),
        b: 0,
        c: 0,
        d: 0,
    }
}

fn lhi_input(g: &mut Source) -> LhiInput {
    match g.int(0u32..3) {
        0 => lhi_cogs_input(g),
        1 => lhi_page_input(g),
        _ => lhi_aux_input(g),
    }
}

fn gen_lhi(g: &mut Source) -> LhiCase {
    let mut inputs: Vec<LhiInput> = Vec::new();
    match g.int(0u32..8) {
        0 => {
            // The CoGS decision corners: the one accepting card, then every
            // single-sample or bus-stuck rejection the A2-1373 host test
            // names.
            for (a, b, c, d) in [
                (8u8, 4u8, 0x50u8, 0u8),
                (8, 4, 0x50, 1),
                (8, 4, 0x50, 2),
                (8, 4, 0x50, 4),
                (8, 4, 0x50, 8),
                (8, 4, 0x50, 16),
                (8, 4, 0x50, 32),
                (8, 0x00, 0x50, 0),
                (8, 0xFF, 0x50, 0),
                (8, 0xA2, 0x50, 0),
                (8, 4, 0xFF, 0),
                (8, 0xA2, 0xA2, 0),
                (0, 4, 0x50, 0),
                (1, 4, 0x50, 0),
            ] {
                inputs.push(LhiInput { kind: 0, a, b, c, d });
            }
        }
        1 => {
            // The page's second way in: every tag feature at the start, the
            // middle and both ends of the page.
            for b in 1u8..=3 {
                for c in [0u8, 0x40, 249, 250] {
                    inputs.push(LhiInput { kind: 1, a: 0x11, b, c, d: 0 });
                }
            }
        }
        2 => {
            // The CRC way in: a solved page, one bit off it, and the bench
            // softSP page (which is not an A2Pico2).
            for (b, d) in [(4u8, 0u8), (4, 0x01), (4, 0xFF), (5, 0), (8, 0), (8, 0x80)] {
                inputs.push(LhiInput { kind: 1, a: 0x5A, b, c: 0x40, d });
            }
        }
        3 => {
            // The SoftSP overlap scan and the case-sensitive tag near miss.
            for (b, c, d) in [
                (9u8, 8u8, 0u8),
                (9, 0x40, 0),
                (9, 0xF0, 0),
                (5, 0, 0),
                (6, 0x40, 0),
                (7, 0x40, 0),
                (7, 0x40, 1),
                (0, 0, 0),
            ] {
                inputs.push(LhiInput { kind: 1, a: 0x33, b, c, d });
            }
        }
        4 => {
            // The aux table: 0/1/8/64 banks and the two boundaries.
            for a in [0u8, 1, 2, 4, 8, 16, 63, 64, 65, 255] {
                inputs.push(LhiInput { kind: 2, a, b: 0, c: 0, d: 0 });
            }
        }
        5 => {
            let n = g.int(2usize..=LHI_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(lhi_input(g));
            }
        }
        _ => {
            inputs.push(lhi_input(g));
        }
    }
    inputs.truncate(LHI_MAX_INPUTS);
    LhiCase { inputs }
}

fn shrink_lhi(c: &LhiCase, visitor: &mut dyn FnMut(LhiCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: LhiCase,
                     visitor: &mut dyn FnMut(LhiCase) -> ControlFlow<()>|
     -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(LhiCase { inputs }, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_lhi(c: &LhiCase, g: &mut Source) -> LhiCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = lhi_input(g);
    } else if m.inputs.len() < LHI_MAX_INPUTS {
        m.inputs.push(lhi_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the lsslot_hw_ids slice, shrinker/mutator attached.
pub fn lhi_gen() -> impl ephyra::Gen<Value = LhiCase> {
    gen_lhi.with_shrink(shrink_lhi).with_mutate(mutate_lhi).boxed()
}

// ---- maux_resolve_route slice (A2-1380, ROCK-72) ----

/// Upper bound on cases per `MrrCase` (the witness bundle needs 79).
pub const MRR_MAX_INPUTS: usize = 80;

/// One maux_resolve_route scenario. `kind` selects:
///   0 `rt_parse` (`a` = max routes, `text` = route.conf)
///   1 `rt_lookup` (`a` = ifaces, `b` = dst, `c` = max, `text`)
///   2 `rt_format_table` (`a` = ifaces, `b` = cap, `text`)
///   3 `rt_format_get` (`a` = dst, `b` = ifaces, `c` = cap, `text`)
///   4 `rt_sl0_routes` (`a` = preloaded n, `b` = max, `text` = netd.conf)
///   5 `rt_ifaces_from_dmesg` (`text` = driver log)
///   6 `rc_hosts_lookup` (`a` = cap, `name`, `text` = hosts)
///   7 `rc_resolv_parse` (`text` = resolv.conf)
///   8 `rc_candidate` (`a` = i, `b` = cap, `name`, `text` = resolv.conf)
///   9 `rc_dns_build_a` (`a` = id, `b` = cap, `name`)
///  10 `dns_build_query` vs `rc_dns_build_a` (`a` = id, `b` = cap, `name`)
///  11 `rc_dns_first_a` (`a` = id, `name` = qname, `text` = reply packet)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MrrInput {
    pub kind: u8,
    pub a: u32,
    pub b: u32,
    pub c: u32,
    pub d: u32,
    pub text: Vec<u8>,
    pub name: Vec<u8>,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MrrCase {
    pub inputs: Vec<MrrInput>,
}

impl MrrCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= MRR_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                i.kind <= 11
                    && i.text.len() <= 4096
                    && i.name.len() <= 256
                    && match i.kind {
                        // The transcript driver parses caps/counts with
                        // `(int)strtol` and clamps them; keep them inside the
                        // clamp ranges so model and driver see the same value
                        // (dst fields may use the full u32 range).
                        0 => i.a <= 32,
                        1 => i.c <= 32,
                        2 => i.b <= 1024,
                        3 => i.c <= 1024,
                        4 => i.a <= 32 && i.b <= 32,
                        5 => true,
                        6 => i.a <= 1024,
                        7 => true,
                        8 => i.a <= 64 && i.b <= 2048,
                        9 | 10 => i.b <= 2048,
                        _ => true,
                    }
            })
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 8
            + self
                .inputs
                .iter()
                .map(|i| {
                    i.a as u64
                        + i.b as u64
                        + i.c as u64
                        + i.d as u64
                        + i.text.len() as u64
                        + i.name.len() as u64
                })
                .sum::<u64>()
    }
}

fn mrr_reply() -> Vec<u8> {
    vec![
        0x12, 0x34, 0x81, 0x80, 0, 1, 0, 1, 0, 0, 0, 0, 1, b'a', 3, b'c', b'o', b'm', 0, 0, 1,
        0, 1, 0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 1, 2, 3, 4,
    ]
}

fn mrr_qd0_reply() -> Vec<u8> {
    vec![
        0x12, 0x34, 0x80, 0x80, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 5, 6,
        7, 8,
    ]
}

fn mrr_mk(kind: u8, a: u32, b: u32, c: u32, d: u32, text: &str, name: &str) -> MrrInput {
    MrrInput {
        kind,
        a,
        b,
        c,
        d,
        text: text.as_bytes().to_vec(),
        name: name.as_bytes().to_vec(),
    }
}

fn mrr_mkbytes(kind: u8, a: u32, b: u32, c: u32, d: u32, text: Vec<u8>, name: &str) -> MrrInput {
    MrrInput { kind, a, b, c, d, text, name: name.as_bytes().to_vec() }
}

/// The A2-1374 built-in table (`MAUX_ROUTE_DEFAULT_TEXT`).
pub const MRR_DEFAULT_TABLE: &str = "10.42.0.0/24 dev w5100 src 10.42.0.2\n203.0.113.0/24 dev cogs\ndefault dev w5100 via 10.42.0.1 metric 100 src 10.42.0.2\n";

/// One tripwire per mutation family; every input is part of the witness.
pub fn mrr_witness_inputs() -> Vec<MrrInput> {
    let mut v = vec![
        // rt_parse: structure, host bits, bounds and malformed-line rejection.
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.0/24 dev w5100\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.55/24 dev w5100\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.0/33 dev w5100\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.0 netmask 255.0.255.0 dev w5100\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.0 netmask 255.255.255.0 dev w5100\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.0/24 dev w5100 via 10.42.0.300\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.0/24 dev w5100 src 10.42.0.256\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.0/24 dev w5100 metric 999\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.0/24 dev eth0\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.0/24 dev w5100 extra\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "default dev w5100 via 10.42.0.1 metric 100 src 10.42.0.2\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "# c\r\n\r\n10.42.0.0/24 dev w5100\r\n", ""),
        mrr_mk(0, 8, 0, 0, 0, MRR_DEFAULT_TABLE, ""),
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.0/24 dev w5100 metric 30\n10.42.0.0/24 dev w5100 metric 10\n", ""),
        mrr_mk(0, 8, 0, 0, 0, "10.42.0.0/24 dev w5100\n10.42.0.0/24 dev cogs\n", ""),
    ];
    let lpm = "10.42.0.0/28 dev cogs\n10.42.0.0/24 dev w5100\ndefault dev w5100 via 10.42.0.1 metric 100\n";
    // rt_lookup: LPM, default, eligibility, metric and exact ties, fallback.
    v.push(mrr_mk(1, 3, 0x0A2A0005, 8, 0, lpm, ""));
    v.push(mrr_mk(1, 3, 0x0A2A00C8, 8, 0, lpm, ""));
    v.push(mrr_mk(1, 3, 0x08080808, 8, 0, lpm, ""));
    v.push(mrr_mk(1, 1, 0x08080808, 8, 0, MRR_DEFAULT_TABLE, ""));
    v.push(mrr_mk(1, 3, 0x08080808, 8, 0, MRR_DEFAULT_TABLE, ""));
    v.push(mrr_mk(1, 1, 0xCB007105, 8, 0, MRR_DEFAULT_TABLE, ""));
    v.push(mrr_mk(1, 3, 0x0A2A0009, 8, 0, "10.42.0.0/24 dev w5100 metric 50\n10.42.0.0/24 dev cogs metric 20\n", ""));
    v.push(mrr_mk(1, 3, 0x0A2A0009, 8, 0, "10.42.0.0/24 dev w5100 metric 20\n10.42.0.0/24 dev cogs metric 20\n", ""));
    // rt_lookup: the single-chip fallback and its exact gate. The A2-1374
    // oracle table (`route_host_test.c`) is mirrored verbatim.
    let fallback_tab = "10.42.0.0/24 dev w5100\ndefault dev w5100 via 10.42.0.1\n";
    v.push(mrr_mk(1, 2, 0x08080808, 8, 0, fallback_tab, ""));
    v.push(mrr_mk(1, 2, 0x0A2A0005, 8, 0, fallback_tab, ""));
    v.push(mrr_mk(1, 3, 0x08080808, 8, 0, fallback_tab, ""));
    v.push(mrr_mk(1, 0, 0x08080808, 8, 0, fallback_tab, ""));
    let no_default = "10.42.0.0/24 dev w5100\n";
    v.push(mrr_mk(1, 1, 0x08080808, 8, 0, no_default, ""));
    v.push(mrr_mk(1, 3, 0x08080808, 8, 0, no_default, ""));
    // rt_format_table / rt_format_get text and bounds.
    v.push(mrr_mk(2, 3, 600, 0, 0, MRR_DEFAULT_TABLE, ""));
    v.push(mrr_mk(2, 3, 40, 0, 0, MRR_DEFAULT_TABLE, ""));
    v.push(mrr_mk(3, 0x0A2A0005, 3, 128, 0, MRR_DEFAULT_TABLE, ""));
    v.push(mrr_mk(3, 0xCB0071FA, 3, 128, 0, MRR_DEFAULT_TABLE, ""));
    v.push(mrr_mk(3, 0x08080808, 3, 128, 0, MRR_DEFAULT_TABLE, ""));
    // rt_sl0_routes synthesis.
    v.push(mrr_mk(4, 0, 8, 0, 0, "ip 10.77.0.2\nmask 255.255.255.0\ngw 10.77.0.1\n", ""));
    v.push(mrr_mk(4, 0, 8, 0, 0, "ip 10.77.0.2\nmask 255.0.255.0\ngw 10.77.0.1\n", ""));
    // A full table returns the caller's count unchanged and appends nothing.
    v.push(mrr_mk(4, 5, 2, 0, 0, "", ""));
    v.push(mrr_mk(4, 5, 2, 0, 0, "ip 10.77.0.2\nmask 255.255.255.0\ngw 10.77.0.1\n", ""));
    // rt_ifaces_from_dmesg tags.
    v.push(mrr_mk(5, 0, 0, 0, 0, "Driver w5100: W5100 slot 3\nDriver cogs: CoGS slot 5\n", ""));
    v.push(mrr_mk(5, 0, 0, 0, 0, "Driver w5100: W5100 slot 9\n", ""));
    v.push(mrr_mk(5, 0, 0, 0, 0, "Driver cogs: CoGS slot 2\nnot a Driver w5100: W5100 slot\n", ""));
    // rc_hosts_lookup: aliases, case, whole fields, CRLF, caps, truncation.
    v.push(mrr_mk(6, 520, 0, 0, 0, "127.0.0.1 localhost\n203.0.113.5 lab1 lab-host apple2e\n# comment\n", "lab-host"));
    v.push(mrr_mk(6, 520, 0, 0, 0, "127.0.0.1 localhost\n203.0.113.5 lab1 lab-host apple2e\n", "LAB-HOST"));
    v.push(mrr_mk(6, 520, 0, 0, 0, "127.0.0.1 lab1\n", "lab"));
    v.push(mrr_mk(6, 520, 0, 0, 0, "127.0.0.1 loop\r\n", "loop"));
    v.push(mrr_mk(6, 520, 0, 0, 0, &format!("{} x\n", "1234567890".repeat(5)), "x"));
    v.push(mrr_mk(6, 520, 0, 0, 0, "1.2.3.4 x\n1.2.3.5 x\n1.2.3.6 x\n", "x"));
    v.push(mrr_mk(6, 4, 0, 0, 0, "1.2.3.4 x\n", "x"));
    v.push(mrr_mk(6, 520, 0, 0, 0, &format!("1.2.3.4 {}\n", "x".repeat(200)), &"x".repeat(103)));
    // An over-long hostname token would truncate to exactly this name if the
    // overflow flag were ignored; the pinned core must skip it instead.
    v.push(mrr_mk(6, 520, 0, 0, 0, &format!("1.2.3.4 {}\n", "x".repeat(70)), &"x".repeat(63)));
    // rc_resolv_parse: first nameserver, invalid first, search caps, CRLF/tabs.
    v.push(mrr_mk(7, 0, 0, 0, 0, "nameserver 10.42.0.1\nnameserver 203.0.113.1\nnameserver 1.1.1.1\n", ""));
    v.push(mrr_mk(7, 0, 0, 0, 0, "nameserver 300.1.1.1\nnameserver 203.0.113.1\n", ""));
    v.push(mrr_mk(7, 0, 0, 0, 0, "search a.com b.org c.com d.com e.com\n", ""));
    v.push(mrr_mk(7, 0, 0, 0, 0, "# c\n\nnameserver\t203.0.113.1 # trailing\n", ""));
    v.push(mrr_mk(7, 0, 0, 0, 0, "nameserver 203.0.113.1\r\n", ""));
    // rc_candidate assembly.
    v.push(mrr_mk(8, 0, 200, 0, 0, "search a.com b.org\n", "host"));
    v.push(mrr_mk(8, 2, 200, 0, 0, "search a.com b.org\n", "host"));
    v.push(mrr_mk(8, 3, 200, 0, 0, "search a.com b.org\n", "host"));
    v.push(mrr_mk(8, 0, 5, 0, 0, "search a.com b.org\n", "host"));
    v.push(mrr_mk(8, 0, 200, 0, 0, "search a.com\n", "host.x"));
    // Query build: rc_dns_build_a bytes and the dns_build_query equivalence.
    let long_label = "a".repeat(64);
    v.push(mrr_mk(9, 0x1234, 64, 0, 0, "", "example.com"));
    v.push(mrr_mk(10, 0x1234, 64, 0, 0, "", "example.com"));
    v.push(mrr_mk(10, 7, 64, 0, 0, "", "a.b"));
    v.push(mrr_mk(10, 1, 64, 0, 0, "", "a."));
    v.push(mrr_mk(10, 1, 64, 0, 0, "", "a..b"));
    v.push(mrr_mk(10, 1, 15, 0, 0, "", "a"));
    v.push(mrr_mk(10, 1, 64, 0, 0, "", &long_label));
    // Reply acceptance: compressed accept plus every reject class.
    let reply = mrr_reply();
    v.push(mrr_mkbytes(11, 0x1234, 0, 0, 0, reply.clone(), "a.com"));
    v.push(mrr_mkbytes(11, 0x4321, 0, 0, 0, reply.clone(), "a.com"));
    v.push(mrr_mkbytes(11, 0x1234, 0, 0, 0, reply.clone(), "b.com"));
    v.push(mrr_mkbytes(11, 0x1234, 0, 0, 0, reply.clone(), "A.COM"));
    let mut nx = reply.clone();
    nx[3] = 0x83;
    v.push(mrr_mkbytes(11, 0x1234, 0, 0, 0, nx, "a.com"));
    let mut tc = reply.clone();
    tc[2] |= 0x02;
    v.push(mrr_mkbytes(11, 0x1234, 0, 0, 0, tc, "a.com"));
    v.push(mrr_mkbytes(11, 0x1234, 0, 0, 0, mrr_qd0_reply(), "a.com"));
    v.push(mrr_mkbytes(11, 0x1234, 0, 0, 0, reply[..11].to_vec(), "a.com"));
    v.push(mrr_mkbytes(11, 0x1234, 0, 0, 0, reply[..25].to_vec(), "a.com"));
    v.push(mrr_mkbytes(11, 0x1234, 0, 0, 0, reply[..reply.len() - 2].to_vec(), "a.com"));
    let mut query = reply.clone();
    query[2] &= !0x80;
    v.push(mrr_mkbytes(11, 0x1234, 0, 0, 0, query, "a.com"));
    let mut noans = reply.clone();
    noans[6] = 0;
    noans[7] = 0;
    v.push(mrr_mkbytes(11, 0x1234, 0, 0, 0, noans, "a.com"));
    v
}

/// One generated step; the pools keep `text`/`name` combinations real.
fn mrr_join(pool: &[&str], g: &mut Source, max: usize) -> Vec<u8> {
    let n = g.int(0usize..=max);
    let mut s = String::new();
    for _ in 0..n {
        s.push_str(pool[g.index(pool.len())]);
    }
    s.into_bytes()
}

fn mrr_conf_pool() -> &'static [&'static str] {
    &[
        "10.42.0.0/24 dev w5100\n",
        "10.42.0.0/28 dev cogs\n",
        "10.42.0.99/24 dev w5100\n",
        "10.42.0.0/33 dev w5100\n",
        "10.42.0.0 netmask 255.0.255.0 dev w5100\n",
        "10.42.0.0/24 dev eth0\n",
        "10.42.0.0/24 dev w5100 metric 999\n",
        "10.42.0.0/24 dev w5100 via 10.42.0.300\n",
        "10.42.0.0/24 dev w5100 extra\n",
        "default dev w5100 via 10.42.0.1 metric 100 src 10.42.0.2\n",
        "203.0.113.0/24 dev cogs\n",
        "# note\n",
        "\r\n",
    ]
}

const MRR_HOSTS_POOL: [&str; 6] = [
    "127.0.0.1 localhost\n",
    "203.0.113.5 lab1 lab-host\n",
    "203.0.113.6 LAB-HOST a2bench\n",
    "# comment\n",
    "bad-token name\n",
    "10.42.0.2 a2bench\r\n",
];

const MRR_RESOLV_POOL: [&str; 7] = [
    "nameserver 10.42.0.1\n",
    "nameserver 10.42.0.2\n",
    "nameserver 300.1.1.1\n",
    "search a.com\n",
    "search b.org c.com\n",
    "domain d.com\n",
    "# comment\n",
];

const MRR_DMESG_POOL: [&str; 5] = [
    "Driver w5100: W5100 slot 3\n",
    "Driver cogs: CoGS slot 5\n",
    "Driver w5100: W5100 slot 9\n",
    "no W5100 found\n",
    "Driver w5100: W5100 slot\n",
];

const MRR_NETD_POOL: [&str; 5] = [
    "ip 10.77.0.2\n",
    "mask 255.255.255.0\n",
    "gw 10.77.0.1\n",
    "mask 255.0.255.0\n",
    "bogus x\n",
];

const MRR_NAME_POOL: [&str; 9] = [
    "localhost", "lab-host", "LAB-HOST", "lab", "a2bench", "name", "x", "host", "example.com",
];

const MRR_ADDR_POOL: [u32; 8] = [
    0x0A2A0005, 0x0A2A00C8, 0x08080808, 0xCB007105, 0x0A2A0000, 0xFFFFFFFF, 0, 0x7F000001,
];

fn mrr_packet(g: &mut Source) -> Vec<u8> {
    match g.int(0u32..7) {
        0 => mrr_reply(),
        1 => {
            let mut p = mrr_reply();
            p[3] = 0x83;
            p
        }
        2 => {
            let mut p = mrr_reply();
            p[2] |= 0x02;
            p
        }
        3 => mrr_qd0_reply(),
        4 => mrr_reply()[..11].to_vec(),
        5 => mrr_reply()[..25].to_vec(),
        _ => {
            let r = mrr_reply();
            r[..r.len() - 2].to_vec()
        }
    }
}

fn mrr_conf(g: &mut Source) -> Vec<u8> {
    mrr_join(mrr_conf_pool(), g, 4)
}

fn mrr_input(g: &mut Source) -> MrrInput {
    let kind = g.int(0u8..=11);
    let ifaces = |g: &mut Source| match g.int(0u32..4) {
        0 => 1,
        1 => 2,
        2 => 3,
        _ => g.int(1u32..=7),
    };
    match kind {
        0 => MrrInput { kind, a: g.int(1u32..=8), b: 0, c: 0, d: 0, text: mrr_conf(g), name: vec![] },
        1 => {
            let a = ifaces(g);
            let b = MRR_ADDR_POOL[g.index(MRR_ADDR_POOL.len())];
            MrrInput { kind, a, b, c: g.int(1u32..=8), d: 0, text: mrr_conf(g), name: vec![] }
        }
        2 => MrrInput {
            kind,
            a: ifaces(g),
            b: g.int(0u32..=600),
            c: 0,
            d: 0,
            text: mrr_conf(g),
            name: vec![],
        },
        3 => MrrInput {
            kind,
            a: MRR_ADDR_POOL[g.index(MRR_ADDR_POOL.len())],
            b: ifaces(g),
            c: g.int(0u32..=200),
            d: 0,
            text: mrr_conf(g),
            name: vec![],
        },
        4 => MrrInput {
            kind,
            a: g.int(0u32..=2),
            b: g.int(1u32..=8),
            c: 0,
            d: 0,
            text: mrr_join(&MRR_NETD_POOL, g, 4),
            name: vec![],
        },
        5 => MrrInput {
            kind,
            a: 0,
            b: 0,
            c: 0,
            d: 0,
            text: mrr_join(&MRR_DMESG_POOL, g, 4),
            name: vec![],
        },
        6 => MrrInput {
            kind,
            a: match g.int(0u32..3) {
                0 => 4,
                1 => 64,
                _ => 520,
            },
            b: 0,
            c: 0,
            d: 0,
            text: mrr_join(&MRR_HOSTS_POOL, g, 4),
            name: MRR_NAME_POOL[g.index(MRR_NAME_POOL.len())].as_bytes().to_vec(),
        },
        7 => MrrInput {
            kind,
            a: 0,
            b: 0,
            c: 0,
            d: 0,
            text: mrr_join(&MRR_RESOLV_POOL, g, 4),
            name: vec![],
        },
        8 => MrrInput {
            kind,
            a: g.int(0u32..=4),
            b: match g.int(0u32..3) {
                0 => 5,
                1 => 64,
                _ => 200,
            },
            c: 0,
            d: 0,
            text: mrr_join(&MRR_RESOLV_POOL, g, 3),
            name: MRR_NAME_POOL[g.index(MRR_NAME_POOL.len())].as_bytes().to_vec(),
        },
        9 | 10 => MrrInput {
            kind,
            a: g.int(0u32..=0xFFFF),
            b: match g.int(0u32..3) {
                0 => 15,
                1 => 64,
                _ => 200,
            },
            c: 0,
            d: 0,
            text: vec![],
            name: MRR_NAME_POOL[g.index(MRR_NAME_POOL.len())].as_bytes().to_vec(),
        },
        _ => MrrInput {
            kind,
            a: if g.bool_with(0.5) { 0x1234 } else { g.int(0u32..=0xFFFF) },
            b: 0,
            c: 0,
            d: 0,
            text: mrr_packet(g),
            name: MRR_NAME_POOL[g.index(MRR_NAME_POOL.len())].as_bytes().to_vec(),
        },
    }
}

fn gen_mrr(g: &mut Source) -> MrrCase {
    let mut inputs: Vec<MrrInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = mrr_witness_inputs(),
        1 => {
            for kind in 0u8..=11 {
                let mut one = mrr_input(g);
                one.kind = kind;
                inputs.push(one);
            }
        }
        2 => {
            let n = g.int(2usize..=MRR_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(mrr_input(g));
            }
        }
        3 => {
            let mut kept = mrr_witness_inputs();
            let i = g.index(kept.len());
            kept[i] = mrr_input(g);
            inputs = kept;
        }
        _ => inputs.push(mrr_input(g)),
    }
    inputs.truncate(MRR_MAX_INPUTS);
    MrrCase { inputs }
}

fn shrink_mrr(c: &MrrCase, visitor: &mut dyn FnMut(MrrCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: MrrCase, visitor: &mut dyn FnMut(MrrCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(MrrCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut v = c.clone();
            let pulled = match field {
                0 if v.inputs[i].a != 0 => {
                    v.inputs[i].a = 0;
                    true
                }
                1 if v.inputs[i].b != 0 => {
                    v.inputs[i].b = 0;
                    true
                }
                2 if v.inputs[i].c != 0 => {
                    v.inputs[i].c = 0;
                    true
                }
                3 if v.inputs[i].d != 0 => {
                    v.inputs[i].d = 0;
                    true
                }
                _ => false,
            };
            if pulled {
                try_visit(v, visitor)?;
            }
        }
        let mut v = c.clone();
        if !v.inputs[i].text.is_empty() {
            let half = v.inputs[i].text.len() / 2;
            v.inputs[i].text.truncate(half);
            try_visit(v, visitor)?;
        }
        let mut v = c.clone();
        if !v.inputs[i].name.is_empty() {
            let half = v.inputs[i].name.len() / 2;
            v.inputs[i].name.truncate(half);
            try_visit(v, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_mrr(c: &MrrCase, g: &mut Source) -> MrrCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = mrr_input(g);
    } else if m.inputs.len() < MRR_MAX_INPUTS {
        m.inputs.push(mrr_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the maux_resolve_route slice, shrinker/mutator attached.
pub fn mrr_gen() -> impl ephyra::Gen<Value = MrrCase> {
    gen_mrr.with_shrink(shrink_mrr).with_mutate(mutate_mrr).boxed()
}

// ---- cogs_async_fetch slice (A2-1394, ROCK-74) ----

/// Upper bound on inputs per `CafCase` (witness bundle needs ~30).
pub const CAF_MAX_INPUTS: usize = 40;

/// One A2-1390 CoGS async scenario. `kind` selects:
///   0 aq lifecycle (p0 acquire 0/1/2, p1 submit_len_idx, p2 timeout_idx,
///     p3 advance_idx, p4 event_op_idx, p5 event_len_idx, p6 flags bits
///     1=double-submit 2=raw-write-busy 4=send-fail 8=second-open)
///   1 http_build+url_ok (p0 ulen_idx, p1 flags_idx, p2 cap_idx)
///   2 jsonget_build+acc (p0 plen_idx, p1 cap_idx, p2 result_idx,
///     p3 vlen_idx, p4 clen1_idx, p5 clen2_idx, p6 diff_mode)
///   3 parses (p0 data_n_idx, p1 data_sock, p2 done_n_idx, p3 status,
///     p4 total_idx, p5 err_n_idx, p6 err_sock, p7 err_code)
///   4 hash helpers (p0 len_idx, p1 cap_idx, p2 has_cogs, p3 digest_len_idx)
///   5 url_ok variants (p0 variant_idx)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CafInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl CafInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> CafInput {
        CafInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
    fn a(acq: u32, slen: u32, to: u32, adv: u32, eop: u32, elen: u32, flags: u32) -> CafInput {
        CafInput::new(0, acq, slen, to, adv, eop, elen, flags, 0)
    }
    fn h(ulen: u32, flags: u32, cap: u32) -> CafInput {
        CafInput::new(1, ulen, flags, cap, 0, 0, 0, 0, 0)
    }
    fn j(plen: u32, cap: u32, res: u32, vlen: u32, c1: u32, c2: u32, diff: u32) -> CafInput {
        CafInput::new(2, plen, cap, res, vlen, c1, c2, diff, 0)
    }
    fn p(dn: u32, ds: u32, on: u32, st: u32, tot: u32, en: u32, es: u32, ec: u32) -> CafInput {
        CafInput::new(3, dn, ds, on, st, tot, en, es, ec)
    }
    fn s(len: u32, cap: u32, cog: u32, dig: u32) -> CafInput {
        CafInput::new(4, len, cap, cog, dig, 0, 0, 0, 0)
    }
    fn u(v: u32) -> CafInput {
        CafInput::new(5, v, 0, 0, 0, 0, 0, 0, 0)
    }
}

pub const CAF_SUBMIT_LENS: [u32; 6] = [0, 1, 3, 255, 1040, 1041];
pub const CAF_TIMEOUTS: [u32; 3] = [0, 1, 100];
pub const CAF_ADVS: [u32; 4] = [0, 1, 100, 101];
pub const CAF_EVENT_OPS: [u32; 5] = [0, 0x91, 0x95, 0x93, 0x94];
pub const CAF_EVENT_LENS: [u32; 7] = [0, 1, 2, 7, 1040, 1041, 1500];
pub const CAF_ULENS: [u32; 7] = [0, 1, 8, 9, 20, 255, 256];
pub const CAF_HTTP_CAPS: [u32; 6] = [0, 10, 11, 266, 267, 512];
pub const CAF_PLENS: [u32; 5] = [0, 1, 3, 255, 256];
pub const CAF_JSON_CAPS: [u32; 6] = [0, 1, 2, 4, 257, 258];
pub const CAF_RESULTS: [u32; 3] = [0, 13, 14];
pub const CAF_VLENS: [u32; 4] = [0, 1, 4, 300];
pub const CAF_CLENS: [u32; 5] = [0, 1, 2, 4, 300];
pub const CAF_DATA_NS: [u32; 4] = [0, 1, 2, 5];
pub const CAF_DONE_NS: [u32; 4] = [0, 6, 7, 8];
pub const CAF_TOTALS: [u32; 4] = [0, 1, 300, 70000];
pub const CAF_ERR_NS: [u32; 4] = [0, 1, 2, 5];
pub const CAF_HASH_LENS: [u32; 5] = [0, 1, 32, 2045, 2046];
pub const CAF_HASH_CAPS: [u32; 6] = [0, 2, 3, 34, 2048, 2049];
pub const CAF_DIGEST_LENS: [u32; 4] = [0, 31, 32, 33];
pub const CAF_URL_VARIANTS: [&str; 8] = [
    "https://a",
    "https://",
    "https:///",
    "http://a",
    "",
    "https:// a",
    "https:/a",
    "https://a/b",
];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CafCase {
    pub inputs: Vec<CafInput>,
}

impl CafCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= CAF_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 2 && i.p1 <= 5 && i.p2 <= 2 && i.p3 <= 3 && i.p4 <= 4 && i.p5 <= 6 && i.p6 <= 15,
                1 => i.p0 <= 6 && i.p1 <= 2 && i.p2 <= 5,
                2 => i.p0 <= 4 && i.p1 <= 5 && i.p2 <= 2 && i.p3 <= 3 && i.p4 <= 4 && i.p5 <= 4 && i.p6 <= 2,
                3 => {
                    i.p0 <= 3 && i.p1 <= 1 && i.p2 <= 3 && i.p3 <= 0xFFFF && i.p4 <= 3 && i.p5 <= 3
                        && i.p6 <= 1 && i.p7 <= 255
                }
                4 => i.p0 <= 4 && i.p1 <= 5 && i.p2 <= 1 && i.p3 <= 3,
                5 => i.p0 <= 7,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 9
            + self
                .inputs
                .iter()
                .map(|i| {
                    ((i.p0 % 64) + (i.p1 % 64) + (i.p2 % 64) + (i.p3 % 64) + (i.p4 % 64)
                        + (i.p5 % 64) + (i.p6 % 64) + (i.p7 % 64)) as u64
                })
                .sum::<u64>()
    }
}

/// One tripwire per `cogs_async_fetch::CAF_MUTATIONS` family.
pub fn caf_witness_inputs() -> Vec<CafInput> {
    vec![
        // Clean DATA stream: never ends the transaction (DataEnds).
        CafInput::a(0, 3, 2, 0, 1, 3, 0),
        // HTTP_DONE match (MatchCount).
        CafInput::a(0, 3, 2, 0, 2, 3, 0),
        // Unrelated event skipped (SkipCount).
        CafInput::a(0, 3, 2, 0, 4, 3, 0),
        // ERROR card_err = payload[1] (CardErrByte/ErrorNotFailed), len 1 and 0 forms.
        CafInput::a(0, 3, 0, 0, 3, 3, 0),
        CafInput::a(0, 3, 0, 0, 3, 1, 0),
        CafInput::a(0, 3, 0, 0, 3, 0, 0),
        // Deadline at exact equality, wins over a queued HTTP_DONE (TimeoutGt).
        CafInput::a(0, 3, 2, 2, 2, 3, 0),
        // Frame gate both sides (FrameGateGe) + len byte order at 255 (LenOrderSwap).
        CafInput::a(0, 4, 2, 0, 2, 3, 0),
        CafInput::a(0, 5, 2, 0, 2, 3, 0),
        CafInput::a(0, 3, 2, 0, 2, 3, 0),
        // Poll clamp at 1500 (ClampRemove).
        CafInput::a(0, 3, 2, 0, 2, 6, 0),
        // Busy rules (BusySubmit/RawWriteBusy/SecondOpen).
        CafInput::a(0, 3, 2, 0, 1, 3, 1),
        CafInput::a(0, 3, 2, 0, 1, 3, 2),
        CafInput::a(0, 3, 2, 0, 1, 3, 8),
        // Lease refusal and transport send failure.
        CafInput::a(1, 3, 2, 0, 2, 3, 0),
        CafInput::a(2, 3, 2, 0, 2, 3, 0),
        CafInput::a(0, 3, 2, 0, 2, 3, 4),
        // No event pending: bounded poll returns 0.
        CafInput::a(0, 3, 2, 0, 0, 0, 0),
        // HTTP build: ulen 255 both caps (HttpUlenGe/HttpMethodLen), flags RETAIN.
        CafInput::h(5, 1, 5),
        CafInput::h(5, 1, 4),
        CafInput::h(4, 0, 5),
        CafInput::h(0, 0, 5),
        CafInput::h(6, 2, 5),
        // JSON build + accumulator consistency (AccBad/AccDoneResult/JsonCapOff).
        CafInput::j(2, 3, 0, 2, 3, 1, 0),
        CafInput::j(2, 3, 0, 2, 3, 1, 1),
        CafInput::j(2, 3, 0, 2, 3, 1, 2),
        CafInput::j(2, 3, 1, 2, 3, 1, 0),
        CafInput::j(4, 4, 0, 2, 3, 1, 0),
        CafInput::j(2, 3, 0, 2, 3, 1, 0),
        // Parses (DataSock/DoneStatusSwap/DoneMin6).
        CafInput::p(2, 1, 2, 0x1234, 2, 2, 0, 9),
        CafInput::p(3, 0, 1, 200, 3, 3, 1, 11),
        CafInput::p(0, 0, 3, 404, 0, 0, 0, 0),
        // Hash helpers (HashAlgo/HashDigestLe/HashWorthLt).
        CafInput::s(3, 4, 1, 2),
        CafInput::s(3, 4, 1, 1),
        CafInput::s(4, 5, 1, 2),
        CafInput::s(3, 4, 0, 2),
        // URL variants (UrlSlash).
        CafInput::u(2),
        CafInput::u(0),
        CafInput::u(3),
    ]
}

fn caf_input_of_kind(g: &mut Source, kind: u8) -> CafInput {
    match kind {
        0 => CafInput::a(
            g.int(0u32..=2),
            g.int(0u32..=5),
            g.int(0u32..=2),
            g.int(0u32..=3),
            g.int(0u32..=4),
            g.int(0u32..=6),
            g.int(0u32..=15),
        ),
        1 => CafInput::h(g.int(0u32..=6), g.int(0u32..=2), g.int(0u32..=5)),
        2 => CafInput::j(
            g.int(0u32..=4),
            g.int(0u32..=5),
            g.int(0u32..=2),
            g.int(0u32..=3),
            g.int(0u32..=4),
            g.int(0u32..=4),
            g.int(0u32..=2),
        ),
        3 => CafInput::p(
            g.int(0u32..=3),
            g.int(0u32..=1),
            g.int(0u32..=3),
            match g.int(0u32..5) {
                0 => 200,
                1 => 404,
                2 => 0x1234,
                3 => 0,
                _ => g.int(0u32..=0xFFFF),
            },
            g.int(0u32..=3),
            g.int(0u32..=3),
            g.int(0u32..=1),
            g.int(0u32..=255),
        ),
        4 => CafInput::s(g.int(0u32..=4), g.int(0u32..=5), g.int(0u32..=1), g.int(0u32..=3)),
        _ => CafInput::u(g.int(0u32..=7)),
    }
}

fn caf_input(g: &mut Source) -> CafInput {
    let kind = g.int(0u8..=5);
    caf_input_of_kind(g, kind)
}

fn gen_caf(g: &mut Source) -> CafCase {
    let mut inputs: Vec<CafInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = caf_witness_inputs(),
        1 => {
            for kind in 0u8..=5 {
                inputs.push(caf_input_of_kind(g, kind));
            }
        }
        2 => {
            inputs = vec![caf_input_of_kind(g, 0), caf_input_of_kind(g, 0), caf_input_of_kind(g, 3)];
        }
        3 => {
            let n = g.int(2usize..=CAF_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(caf_input(g));
            }
        }
        _ => inputs.push(caf_input(g)),
    }
    inputs.truncate(CAF_MAX_INPUTS);
    CafCase { inputs }
}

fn shrink_caf(c: &CafCase, visitor: &mut dyn FnMut(CafCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: CafCase, visitor: &mut dyn FnMut(CafCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(CafCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..8usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                3 => c.inputs[i].p3,
                4 => c.inputs[i].p4,
                5 => c.inputs[i].p5,
                6 => c.inputs[i].p6,
                _ => c.inputs[i].p7,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                3 => cand.inputs[i].p3 = 0,
                4 => cand.inputs[i].p4 = 0,
                5 => cand.inputs[i].p5 = 0,
                6 => cand.inputs[i].p6 = 0,
                _ => cand.inputs[i].p7 = 0,
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_caf(c: &CafCase, g: &mut Source) -> CafCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = caf_input(g);
    } else if m.inputs.len() < CAF_MAX_INPUTS {
        m.inputs.push(caf_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogs_async_fetch slice, shrinker/mutator attached.
pub fn caf_gen() -> impl ephyra::Gen<Value = CafCase> {
    gen_caf.with_shrink(shrink_caf).with_mutate(mutate_caf).boxed()
}

// ---- cogs_offload_callers slice (A2-1401, ROCK-75) ----

/// Upper bound on inputs per `CoCase` (witness bundle needs ~32).
pub const CO_MAX_INPUTS: usize = 40;

/// One A2-1397 CoGS offload-caller scenario. `kind` selects:
///   0 resolve build/parse (p0 namelen_idx, p1 cap_idx, p2 result_idx,
///     p3 naddr_idx, p4 reply_len_mode, p5 max_idx, p6 has_cogs)
///   1 random build/parse (p0 count_idx, p1 cap_idx, p2 replylen_idx,
///     p3 want_idx, p4 has_cogs)
///   2 httpget dispatch (p0 scheme_idx, p1 hostlen_idx, p2 port_idx,
///     p3 pathlen_idx)
///   3 status/head/location (p0 hdr_idx)
///   4 random chunking + worthwhile + opcodes (p0 len_idx, p1 has_cogs)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CoInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl CoInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> CoInput {
        CoInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
    fn r(namelen: u32, cap: u32, res: u32, naddr: u32, mode: u32, max: u32, cog: u32) -> CoInput {
        CoInput::new(0, namelen, cap, res, naddr, mode, max, cog, 0)
    }
    fn n(count: u32, cap: u32, rlen: u32, want: u32, cog: u32) -> CoInput {
        CoInput::new(1, count, cap, rlen, want, cog, 0, 0, 0)
    }
    fn d(scheme: u32, hostlen: u32, port: u32, pathlen: u32) -> CoInput {
        CoInput::new(2, scheme, hostlen, port, pathlen, 0, 0, 0, 0)
    }
    fn s(hdr: u32) -> CoInput {
        CoInput::new(3, hdr, 0, 0, 0, 0, 0, 0, 0)
    }
    fn c(len: u32, cog: u32) -> CoInput {
        CoInput::new(4, len, cog, 0, 0, 0, 0, 0, 0)
    }
}

pub const CO_NAME_LENS: [u32; 5] = [0, 1, 3, 255, 256];
pub const CO_CAPS: [u32; 5] = [0, 1, 3, 255, 256];
pub const CO_RESULTS: [u32; 4] = [0, 1, 2, 3];
pub const CO_NADDRS: [u32; 4] = [0, 1, 4, 5];
pub const CO_MAXES: [u32; 3] = [0, 1, 5];
pub const CO_COUNTS: [u32; 5] = [0, 1, 255, 256, 300];
pub const CO_RCAPS: [u32; 3] = [0, 1, 2];
pub const CO_REPLY_LENS: [u32; 5] = [0, 1, 254, 255, 256];
pub const CO_WANTS: [u32; 3] = [0, 1, 255];
pub const CO_SCHEMES: [&str; 3] = ["http://", "https://", "ftp://"];
pub const CO_HOST_LENS: [u32; 6] = [0, 1, 5, 63, 64, 65];
pub const CO_PORT_SEGS: [&str; 8] = ["", ":80", ":0", ":65535", ":65536", ":12a3", ":", ""];
pub const CO_PATH_LENS: [u32; 5] = [0, 1, 2, 95, 96];
pub const CO_CHUNK_LENS: [u32; 6] = [0, 1, 255, 256, 510, 511];
pub const CO_HDRS: [&str; 7] = [
    "HTTP/1.1 200 OK\r\n\r\n",
    "HTTP/1.0 404 Not Found\r\n\r\n",
    "HTTP/1.1 99 X\r\n\r\n",
    "HTTP/1.1 2000 X\r\n\r\n",
    "HTTP/1.1 abc\r\n\r\n",
    "ICY 200\r\n\r\n",
    "HTTP/1.1 301 Moved\r\nLocation: https://x/\r\n\r\n",
];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CoCase {
    pub inputs: Vec<CoInput>,
}

impl CoCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= CO_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 4 && i.p1 <= 4 && i.p2 <= 3 && i.p3 <= 3 && i.p4 <= 2 && i.p5 <= 2 && i.p6 <= 1,
                1 => i.p0 <= 4 && i.p1 <= 2 && i.p2 <= 4 && i.p3 <= 2 && i.p4 <= 1,
                2 => i.p0 <= 2 && i.p1 <= 5 && i.p2 <= 7 && i.p3 <= 4,
                3 => i.p0 <= 6,
                4 => i.p0 <= 5 && i.p1 <= 1,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 9
            + self
                .inputs
                .iter()
                .map(|i| {
                    ((i.p0 % 64) + (i.p1 % 64) + (i.p2 % 64) + (i.p3 % 64) + (i.p4 % 64)
                        + (i.p5 % 64) + (i.p6 % 64) + (i.p7 % 64)) as u64
                })
                .sum::<u64>()
    }
}

/// One tripwire per `cogs_offload_callers::CO_MUTATIONS` family.
pub fn co_witness_inputs() -> Vec<CoInput> {
    vec![
        // Resolve build gates (ResolveCapEq/ResolveMaxGe).
        CoInput::r(2, 2, 0, 1, 0, 2, 1),
        CoInput::r(3, 3, 0, 1, 0, 2, 1),
        CoInput::r(1, 4, 0, 0, 0, 2, 0),
        CoInput::r(4, 4, 0, 1, 0, 2, 1),
        // Resolve parse: result map (ResolveResultSwap), naddr>4 (ResolveNaddrBound),
        // exact-len bound (ResolveLenBound), max gate (ResolveMaxGate).
        CoInput::r(1, 4, 1, 0, 0, 2, 1),
        CoInput::r(1, 4, 2, 0, 0, 2, 1),
        CoInput::r(1, 4, 3, 0, 0, 2, 1),
        CoInput::r(1, 4, 0, 3, 0, 2, 1),
        CoInput::r(1, 4, 0, 2, 0, 2, 1),
        CoInput::r(1, 4, 0, 1, 1, 2, 1),
        CoInput::r(1, 4, 0, 1, 0, 0, 1),
        // Random build/parse/worthwhile (RandomCount0/RandomMaxGe/RandomByte/RandomParseShort/RandomWorth).
        CoInput::n(0, 1, 3, 1, 1),
        CoInput::n(2, 1, 3, 2, 1),
        CoInput::n(3, 1, 3, 2, 1),
        CoInput::n(1, 2, 4, 0, 0),
        CoInput::n(1, 2, 2, 2, 1),
        CoInput::n(1, 2, 3, 2, 1),
        // httpget dispatch: https build (HttpMethodLen), plain parse edges
        // (UrlSchemeLen/PortDefault/PortBound/ColonSlash/HostCap).
        CoInput::d(1, 2, 0, 2),
        CoInput::d(1, 0, 0, 0),
        CoInput::d(1, 0, 0, 2),
        CoInput::d(0, 2, 0, 0),
        CoInput::d(0, 2, 3, 2),
        CoInput::d(0, 2, 4, 2),
        CoInput::d(0, 2, 5, 2),
        CoInput::d(0, 2, 7, 2),
        CoInput::d(0, 3, 0, 2),
        CoInput::d(0, 4, 0, 2),
        CoInput::d(0, 1, 6, 2),
        CoInput::d(2, 2, 0, 2),
        // Status/head/location (StatusStrict/HeadEndOff).
        CoInput::s(0),
        CoInput::s(2),
        CoInput::s(3),
        CoInput::s(6),
        CoInput::s(4),
        // Chunking/opcodes (RandomMaxConst/ResolveOpcode).
        CoInput::c(3, 1),
        CoInput::c(4, 0),
        CoInput::c(0, 1),
    ]
}

fn co_input_of_kind(g: &mut Source, kind: u8) -> CoInput {
    match kind {
        0 => CoInput::r(
            g.int(0u32..=4),
            g.int(0u32..=4),
            g.int(0u32..=3),
            g.int(0u32..=3),
            g.int(0u32..=2),
            g.int(0u32..=2),
            g.int(0u32..=1),
        ),
        1 => CoInput::n(g.int(0u32..=4), g.int(0u32..=2), g.int(0u32..=4), g.int(0u32..=2), g.int(0u32..=1)),
        2 => CoInput::d(g.int(0u32..=2), g.int(0u32..=5), g.int(0u32..=7), g.int(0u32..=4)),
        3 => CoInput::s(g.int(0u32..=6)),
        _ => CoInput::c(g.int(0u32..=5), g.int(0u32..=1)),
    }
}

fn co_input(g: &mut Source) -> CoInput {
    let kind = g.int(0u8..=4);
    co_input_of_kind(g, kind)
}

fn gen_co(g: &mut Source) -> CoCase {
    let mut inputs: Vec<CoInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = co_witness_inputs(),
        1 => {
            for kind in 0u8..=4 {
                inputs.push(co_input_of_kind(g, kind));
            }
        }
        2 => {
            inputs = vec![co_input_of_kind(g, 2), co_input_of_kind(g, 0), co_input_of_kind(g, 1)];
        }
        3 => {
            let n = g.int(2usize..=CO_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(co_input(g));
            }
        }
        _ => inputs.push(co_input(g)),
    }
    inputs.truncate(CO_MAX_INPUTS);
    CoCase { inputs }
}

fn shrink_co(c: &CoCase, visitor: &mut dyn FnMut(CoCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: CoCase, visitor: &mut dyn FnMut(CoCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(CoCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..8usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                3 => c.inputs[i].p3,
                4 => c.inputs[i].p4,
                5 => c.inputs[i].p5,
                6 => c.inputs[i].p6,
                _ => c.inputs[i].p7,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                3 => cand.inputs[i].p3 = 0,
                4 => cand.inputs[i].p4 = 0,
                5 => cand.inputs[i].p5 = 0,
                6 => cand.inputs[i].p6 = 0,
                _ => cand.inputs[i].p7 = 0,
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_co(c: &CoCase, g: &mut Source) -> CoCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = co_input(g);
    } else if m.inputs.len() < CO_MAX_INPUTS {
        m.inputs.push(co_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogs_offload_callers slice, shrinker/mutator attached.
pub fn co_gen() -> impl ephyra::Gen<Value = CoCase> {
    gen_co.with_shrink(shrink_co).with_mutate(mutate_co).boxed()
}

// ---- cogs_aq_once_lease slice (A2-1417, ROCK-77) ----

/// Upper bound on inputs per `CaCase` (the witness bundle needs ~21).
pub const CA_MAX_INPUTS: usize = 40;

/// One A2-1413/A2-1415 scenario. `kind` selects:
///   0 `cogs_aq_time_once` (p0 lease 0 free/1 ENODEV/2 busy, p1 event,
///     p2 op 0 TIME/1 LOCALTIME/2 PREFS, p3 cap index, p4 deadline flag)
///   1 `cogs_aq_random_once` (p0 lease, p1 event, p2 len, p4 deadline)
///   2 `cogs_aq_open`/`close` (p0 lease)
///   3 `cogs_aq_hash_once` (p0 lease, p1 event != 1 (short hang), p2 data
///     len, p4 deadline)
///   4 `cogs_time.h` differential (p0 seconds row, p1 tz row)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CaInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl CaInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32) -> CaInput {
        CaInput { kind, p0, p1, p2, p3, p4, p5: 0, p6: 0, p7: 0 }
    }
    fn t(lease: u32, event: u32, op: u32, cap: u32, dl: u32) -> CaInput {
        CaInput::new(0, lease, event, op, cap, dl)
    }
    fn r(lease: u32, event: u32, len: u32, dl: u32) -> CaInput {
        CaInput::new(1, lease, event, len, 0, dl)
    }
    fn o(lease: u32) -> CaInput {
        CaInput::new(2, lease, 0, 0, 0, 0)
    }
    fn h(lease: u32, event: u32, len: u32, dl: u32) -> CaInput {
        CaInput::new(3, lease, event, len, 0, dl)
    }
    fn c(secs: u32, tz: u32) -> CaInput {
        CaInput::new(4, secs, tz, 0, 0, 0)
    }
}

pub const CA_LEASES: [u32; 3] = [0, 1, 2];
pub const CA_EVENTS: [u32; 8] = [0, 1, 2, 3, 4, 5, 6, 7];
pub const CA_OPS: [u32; 3] = [0, 1, 2];
pub const CA_CAPS: [u32; 6] = [0, 1, 2, 4, 6, 8];
pub const CA_LENS: [u32; 5] = [0, 1, 255, 256, 300];
pub const CA_DL: [u32; 2] = [0, 1];
pub const CA_HLENS: [u32; 3] = [0, 3, 1037];
pub const CA_SECS: [u32; 10] = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9];
pub const CA_TZ: [u32; 7] = [0, 1, 2, 3, 4, 5, 6];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CaCase {
    pub inputs: Vec<CaInput>,
}

impl CaCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= CA_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 2 && i.p1 <= 7 && i.p2 <= 2 && i.p3 <= 5 && i.p4 <= 1,
                1 => i.p0 <= 2 && i.p1 <= 7 && i.p2 <= 300 && i.p3 == 0 && i.p4 <= 1,
                2 => i.p0 <= 2 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0,
                3 => i.p0 <= 2 && i.p1 <= 7
                    && (i.p2 == 0 || i.p2 == 3 || i.p2 == 1037) && i.p3 == 0 && i.p4 <= 1,
                4 => i.p0 <= 9 && i.p1 <= 6 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 9
            + self
                .inputs
                .iter()
                .map(|i| {
                    ((i.p0 % 64) + (i.p1 % 64) + (i.p2 % 64) + (i.p3 % 64) + (i.p4 % 64)
                        + (i.p5 % 64) + (i.p6 % 64) + (i.p7 % 64)) as u64
                })
                .sum::<u64>()
    }
}

/// One tripwire per `cogs_aq_once_lease::CA_MUTATIONS` family.
pub fn ca_witness_inputs() -> Vec<CaInput> {
    vec![
        CaInput::t(0, 0, 0, 2, 0),
        CaInput::t(0, 0, 0, 3, 0),
        CaInput::t(0, 2, 0, 3, 0),
        CaInput::t(0, 5, 0, 3, 1),
        CaInput::t(0, 3, 1, 3, 0),
        CaInput::t(0, 7, 0, 3, 0),
        CaInput::t(1, 0, 0, 3, 0),
        CaInput::t(2, 0, 0, 3, 0),
        CaInput::r(0, 0, 0, 0),
        CaInput::r(0, 0, 255, 0),
        CaInput::r(0, 0, 300, 0),
        CaInput::r(0, 1, 300, 0),
        CaInput::r(0, 2, 255, 0),
        CaInput::r(0, 5, 255, 1),
        CaInput::h(0, 0, 3, 0),
        CaInput::h(0, 1, 3, 0),
        CaInput::h(0, 3, 0, 0),
        CaInput::h(0, 5, 1037, 1),
        CaInput::o(0),
        CaInput::o(1),
        CaInput::o(2),
        CaInput::c(3, 0),
        CaInput::c(7, 1),
        CaInput::c(6, 0),
        CaInput::c(8, 0),
    ]
}

fn ca_input_of_kind(g: &mut Source, kind: u8) -> CaInput {
    match kind {
        0 => CaInput::t(*g.pick(&CA_LEASES), *g.pick(&CA_EVENTS), *g.pick(&CA_OPS), *g.pick(&CA_CAPS), *g.pick(&CA_DL)),
        1 => CaInput::r(*g.pick(&CA_LEASES), *g.pick(&CA_EVENTS), *g.pick(&CA_LENS), *g.pick(&CA_DL)),
        2 => CaInput::o(*g.pick(&CA_LEASES)),
        3 => CaInput::h(*g.pick(&CA_LEASES), *g.pick(&CA_EVENTS), *g.pick(&CA_HLENS), *g.pick(&CA_DL)),
        _ => CaInput::c(*g.pick(&CA_SECS), *g.pick(&CA_TZ)),
    }
}

fn ca_input(g: &mut Source) -> CaInput {
    let kind = g.int(0u8..5);
    ca_input_of_kind(g, kind)
}

fn gen_ca(g: &mut Source) -> CaCase {
    let mut inputs: Vec<CaInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = ca_witness_inputs(),
        1 => {
            for kind in 0u8..=4 {
                inputs.push(ca_input_of_kind(g, kind));
            }
        }
        2 => {
            inputs = vec![ca_input_of_kind(g, 4), ca_input_of_kind(g, 0), ca_input_of_kind(g, 1)];
        }
        3 => {
            let n = g.int(2usize..=CA_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(ca_input(g));
            }
        }
        _ => inputs.push(ca_input(g)),
    }
    inputs.truncate(CA_MAX_INPUTS);
    CaCase { inputs }
}

fn shrink_ca(c: &CaCase, visitor: &mut dyn FnMut(CaCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: CaCase, visitor: &mut dyn FnMut(CaCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(CaCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..5usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                3 => c.inputs[i].p3,
                _ => c.inputs[i].p4,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                3 => cand.inputs[i].p3 = 0,
                _ => cand.inputs[i].p4 = 0,
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_ca(c: &CaCase, g: &mut Source) -> CaCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = ca_input(g);
    } else if m.inputs.len() < CA_MAX_INPUTS {
        m.inputs.push(ca_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogs_aq_once_lease slice, shrinker/mutator attached.
pub fn ca_gen() -> impl ephyra::Gen<Value = CaCase> {
    gen_ca.with_shrink(shrink_ca).with_mutate(mutate_ca).boxed()
}

// ---- cogs_resolve_fallthrough slice (A2-1430, ROCK-80) ----

/// Upper bound on inputs per `RfCase` (the witness bundle needs ~17).
pub const RF_MAX_INPUTS: usize = 40;

/// One resolver scenario: p0 chip (0 valid / 1 short / 2 `$93` / 3 timeout /
/// 4 ENODEV / 5 EBUSY / 6 no backend), p1 UDP (0 ok / 1 truncated /
/// 2 open ENODEV / 3 deadline), p2 name (0 cogs.test / 1 literal /
/// 2 hosts / 3 empty / 4 overlong), p3 gateway (0/1).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct RfInput {
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl RfInput {
    fn new(p0: u32, p1: u32, p2: u32, p3: u32) -> RfInput {
        RfInput { p0, p1, p2, p3, p4: 0, p5: 0, p6: 0, p7: 0 }
    }
}

pub const RF_CHIPS: [u32; 7] = [0, 1, 2, 3, 4, 5, 6];
pub const RF_UDPS: [u32; 4] = [0, 1, 2, 3];
pub const RF_NAMES: [u32; 5] = [0, 1, 2, 3, 4];
pub const RF_GWS: [u32; 2] = [0, 1];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct RfCase {
    pub inputs: Vec<RfInput>,
}

impl RfCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= RF_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                i.p0 <= 6 && i.p1 <= 3 && i.p2 <= 4 && i.p3 <= 1
                    && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 9
            + self
                .inputs
                .iter()
                .map(|i| (i.p0 + i.p1 + i.p2 + i.p3 + i.p4 + i.p5 + i.p6 + i.p7) as u64)
                .sum::<u64>()
    }
}

/// One tripwire per `cogs_resolve_fallthrough::RF_MUTATIONS` family.
pub fn rf_witness_inputs() -> Vec<RfInput> {
    vec![
        RfInput::new(0, 0, 0, 0),
        RfInput::new(0, 0, 0, 1),
        RfInput::new(1, 0, 0, 0),
        RfInput::new(2, 0, 0, 0),
        RfInput::new(3, 0, 0, 0),
        RfInput::new(4, 0, 0, 0),
        RfInput::new(5, 0, 0, 0),
        RfInput::new(6, 0, 0, 0),
        RfInput::new(4, 1, 0, 0),
        RfInput::new(4, 1, 0, 1),
        RfInput::new(4, 2, 0, 1),
        RfInput::new(4, 3, 0, 1),
        RfInput::new(0, 0, 1, 1),
        RfInput::new(0, 0, 2, 1),
        RfInput::new(0, 0, 3, 1),
        RfInput::new(0, 0, 4, 1),
        RfInput::new(0, 0, 4, 0),
    ]
}

fn rf_input(g: &mut Source) -> RfInput {
    RfInput::new(*g.pick(&RF_CHIPS), *g.pick(&RF_UDPS), *g.pick(&RF_NAMES), *g.pick(&RF_GWS))
}

fn gen_rf(g: &mut Source) -> RfCase {
    let mut inputs: Vec<RfInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = rf_witness_inputs(),
        1 => {
            for chip in 0u32..=6 {
                inputs.push(RfInput::new(chip, *g.pick(&RF_UDPS), *g.pick(&RF_NAMES), *g.pick(&RF_GWS)));
            }
        }
        2 => {
            inputs = vec![RfInput::new(0, 0, 0, 0), RfInput::new(4, 0, 0, 1), RfInput::new(6, 0, 1, 0)];
        }
        3 => {
            let n = g.int(2usize..=RF_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(rf_input(g));
            }
        }
        _ => inputs.push(rf_input(g)),
    }
    inputs.truncate(RF_MAX_INPUTS);
    RfCase { inputs }
}

fn shrink_rf(c: &RfCase, visitor: &mut dyn FnMut(RfCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: RfCase, visitor: &mut dyn FnMut(RfCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(RfCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                _ => c.inputs[i].p3,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                _ => cand.inputs[i].p3 = 0,
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_rf(c: &RfCase, g: &mut Source) -> RfCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = rf_input(g);
    } else if m.inputs.len() < RF_MAX_INPUTS {
        m.inputs.push(rf_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogs_resolve_fallthrough slice, shrinker/mutator attached.
pub fn rf_gen() -> impl ephyra::Gen<Value = RfCase> {
    gen_rf.with_shrink(shrink_rf).with_mutate(mutate_rf).boxed()
}

// ---- pty_a2xterm_poll slice (A2-1405, ROCK-76) ----

/// Upper bound on inputs per `PtCase` (witness bundle needs ~24).
pub const PT_MAX_INPUTS: usize = 40;

/// One A2-1399 scenario. `kind` selects:
///   0 `net_poll_fd` (p0 conn_idx)
///   1 a2xterm loop head (p0 from_fd_idx, p1 conn_idx, p2 ready_idx)
///   2 loop-exit decision mirror (p0 ready_idx, p1 read_idx, p2 netrc_idx,
///     p3 connected, p4 avail_idx, p5 conn_kind_idx, p6 event_idx)
///   3 PTY pipe semantics (p0 mode: 0 empty, 1 write+poll+read+repoll)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PtInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl PtInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> PtInput {
        PtInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
    fn n(conn: u32) -> PtInput {
        PtInput::new(0, conn, 0, 0, 0, 0, 0, 0, 0)
    }
    fn l(from: u32, conn: u32, ready: u32) -> PtInput {
        PtInput::new(1, from, conn, ready, 0, 0, 0, 0, 0)
    }
    fn e(ready: u32, read: u32, netrc: u32, conn: u32, avail: u32, ckind: u32, ev: u32) -> PtInput {
        PtInput::new(2, ready, read, netrc, conn, avail, ckind, ev, 0)
    }
    fn p(mode: u32) -> PtInput {
        PtInput::new(3, mode, 0, 0, 0, 0, 0, 0, 0)
    }
}

/// conn kinds: 0 = 0 (unopened), 1 = NET_FD(0), 2 = NET_FD(5), 3 = 3
/// (gateway handle), 4 = 0x108 (past the chip window), 5 = NET_FD(7).
pub const PT_CONN_KINDS: [u32; 6] = [0, 1, 2, 3, 4, 5];
pub const PT_FROM_FDS: [u32; 4] = [0, 1, 5, 7];
pub const PT_READY: [i32; 3] = [-1, 0, 1];
pub const PT_READS: [i32; 3] = [-1, 0, 3];
pub const PT_AVAILS: [u32; 5] = [0, 1, 31, 32, 100];
pub const PT_EVENTS: [i32; 4] = [-1, 0, 1, 2];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PtCase {
    pub inputs: Vec<PtInput>,
}

impl PtCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= PT_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 5,
                1 => i.p0 <= 3 && i.p1 <= 5 && i.p2 <= 2,
                2 => i.p0 <= 2 && i.p1 <= 2 && i.p2 <= 1 && i.p3 <= 1 && i.p4 <= 4 && i.p5 <= 5 && i.p6 <= 3,
                3 => i.p0 <= 1,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 9
            + self
                .inputs
                .iter()
                .map(|i| {
                    ((i.p0 % 64) + (i.p1 % 64) + (i.p2 % 64) + (i.p3 % 64) + (i.p4 % 64)
                        + (i.p5 % 64) + (i.p6 % 64) + (i.p7 % 64)) as u64
                })
                .sum::<u64>()
    }
}

/// One tripwire per `pty_a2xterm_poll::PT_MUTATIONS` family.
pub fn pt_witness_inputs() -> Vec<PtInput> {
    vec![
        // net_poll_fd: closed, chip fd0, chip fd5, gateway, past-window, chip fd7.
        PtInput::n(0),
        PtInput::n(1),
        PtInput::n(2),
        PtInput::n(3),
        PtInput::n(4),
        PtInput::n(5),
        // Loop head: deadline recorded, wmask composition, guard/bound edges.
        PtInput::l(1, 2, 2),
        PtInput::l(1, 1, 2),
        PtInput::l(0, 5, 2),
        PtInput::l(2, 0, 2),
        PtInput::l(3, 3, 0),
        PtInput::l(1, 2, 0),
        // Loop-exit decisions.
        PtInput::e(0, 0, 0, 1, 0, 0, 0),
        PtInput::e(2, 0, 0, 1, 0, 0, 0),
        PtInput::e(2, 2, 0, 1, 0, 0, 0),
        PtInput::e(2, 2, 0, 0, 0, 0, 0),
        PtInput::e(2, 2, 1, 1, 0, 0, 0),
        PtInput::e(1, 1, 0, 1, 3, 2, 2),
        PtInput::e(1, 1, 0, 1, 1, 1, 0),
        PtInput::e(1, 1, 0, 1, 1, 3, 2),
        // PTY pipe semantics.
        PtInput::p(1),
        PtInput::p(0),
    ]
}

fn pt_input_of_kind(g: &mut Source, kind: u8) -> PtInput {
    match kind {
        0 => PtInput::n(g.int(0u32..=5)),
        1 => PtInput::l(g.int(0u32..=3), g.int(0u32..=5), g.int(0u32..=2)),
        2 => PtInput::e(
            g.int(0u32..=2),
            g.int(0u32..=2),
            g.int(0u32..=1),
            g.int(0u32..=1),
            g.int(0u32..=4),
            g.int(0u32..=5),
            g.int(0u32..=3),
        ),
        _ => PtInput::p(g.int(0u32..=1)),
    }
}

fn pt_input(g: &mut Source) -> PtInput {
    let kind = g.int(0u8..=3);
    pt_input_of_kind(g, kind)
}

fn gen_pt(g: &mut Source) -> PtCase {
    let mut inputs: Vec<PtInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = pt_witness_inputs(),
        1 => {
            for kind in 0u8..=3 {
                inputs.push(pt_input_of_kind(g, kind));
            }
        }
        2 => {
            inputs = vec![pt_input_of_kind(g, 1), pt_input_of_kind(g, 2), pt_input_of_kind(g, 0)];
        }
        3 => {
            let n = g.int(2usize..=PT_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(pt_input(g));
            }
        }
        _ => inputs.push(pt_input(g)),
    }
    inputs.truncate(PT_MAX_INPUTS);
    PtCase { inputs }
}

fn shrink_pt(c: &PtCase, visitor: &mut dyn FnMut(PtCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: PtCase, visitor: &mut dyn FnMut(PtCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(PtCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..8usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                3 => c.inputs[i].p3,
                4 => c.inputs[i].p4,
                5 => c.inputs[i].p5,
                6 => c.inputs[i].p6,
                _ => c.inputs[i].p7,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                3 => cand.inputs[i].p3 = 0,
                4 => cand.inputs[i].p4 = 0,
                5 => cand.inputs[i].p5 = 0,
                6 => cand.inputs[i].p6 = 0,
                _ => cand.inputs[i].p7 = 0,
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_pt(c: &PtCase, g: &mut Source) -> PtCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = pt_input(g);
    } else if m.inputs.len() < PT_MAX_INPUTS {
        m.inputs.push(pt_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the pty_a2xterm_poll slice, shrinker/mutator attached.
pub fn pt_gen() -> impl ephyra::Gen<Value = PtCase> {
    gen_pt.with_shrink(shrink_pt).with_mutate(mutate_pt).boxed()
}

// ---- cogs_hash_pkg_manifest slice (A2-1408, ROCK-77) ----

/// Upper bound on inputs per `HpCase` (witness bundle needs ~26).
pub const HP_MAX_INPUTS: usize = 40;

/// One A2-1406 scenario. `kind` selects:
///   0 sha256sum/pkg HASH decision + `cogs_aq_hash_once` (p0 len_idx,
///     p1 has_cogs, p2 card_mode: 0 ok, 1 absent, 2 busy, 3 error,
///     4 timeout, 5 short reply)
///   1 hash build/digest/worthwhile (p0 len_idx, p1 cap_idx,
///     p2 digest_len_idx, p3 has_cogs)
///   2 pkg manifest (p0 nfields, p1 sha_len_idx, p2 size_idx,
///     p3 fits_idx, p4 verify_idx)
///   3 test-lan-utils emu gate mirror (p0 args_idx)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HpInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl HpInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> HpInput {
        HpInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
    fn h(len: u32, cog: u32, mode: u32) -> HpInput {
        HpInput::new(0, len, cog, mode, 0, 0, 0, 0, 0)
    }
    fn b(len: u32, cap: u32, dig: u32, cog: u32) -> HpInput {
        HpInput::new(1, len, cap, dig, cog, 0, 0, 0, 0)
    }
    fn m(nf: u32, sha: u32, size: u32, fits: u32, verify: u32) -> HpInput {
        HpInput::new(2, nf, sha, size, fits, verify, 0, 0, 0)
    }
    fn e(args: u32) -> HpInput {
        HpInput::new(3, args, 0, 0, 0, 0, 0, 0, 0)
    }
}

pub const HP_LENS: [u32; 6] = [0, 1, 32, 1037, 1038, 2045];
pub const HP_BUILD_LENS: [u32; 6] = [0, 1, 1037, 1038, 2045, 2046];
pub const HP_CAPS: [u32; 4] = [0, 3, 1040, 2048];
pub const HP_DIGEST_LENS: [u32; 4] = [0, 31, 32, 33];
pub const HP_SHA_LENS: [u32; 5] = [0, 1, 63, 64, 65];
pub const HP_SIZES: [&str; 4] = ["123", "", "12a", "-1"];
pub const HP_FITS: [i64; 4] = [0, 1, 1037, 1038];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HpCase {
    pub inputs: Vec<HpInput>,
}

impl HpCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= HP_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 5 && i.p1 <= 1 && i.p2 <= 5,
                1 => i.p0 <= 5 && i.p1 <= 3 && i.p2 <= 3 && i.p3 <= 1,
                2 => i.p0 <= 3 && i.p1 <= 4 && i.p2 <= 3 && i.p3 <= 3 && i.p4 <= 1,
                3 => i.p0 <= 5,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 9
            + self
                .inputs
                .iter()
                .map(|i| {
                    ((i.p0 % 64) + (i.p1 % 64) + (i.p2 % 64) + (i.p3 % 64) + (i.p4 % 64)
                        + (i.p5 % 64) + (i.p6 % 64) + (i.p7 % 64)) as u64
                })
                .sum::<u64>()
    }
}

/// One tripwire per `cogs_hash_pkg_manifest::HP_MUTATIONS` family.
pub fn hp_witness_inputs() -> Vec<HpInput> {
    vec![
        // HASH decision: in-cap card ok, over AQ cap, no card, busy,
        // error reply, timeout, short reply, zero length.
        HpInput::h(2, 1, 0),
        HpInput::h(3, 1, 0),
        HpInput::h(4, 1, 0),
        HpInput::h(5, 1, 0),
        HpInput::h(2, 1, 1),
        HpInput::h(2, 1, 2),
        HpInput::h(2, 1, 3),
        HpInput::h(2, 1, 4),
        HpInput::h(2, 1, 5),
        HpInput::h(0, 1, 0),
        HpInput::h(2, 0, 0),
        // Build/digest/worthwhile boundaries.
        HpInput::b(2, 2, 2, 1),
        HpInput::b(3, 3, 2, 1),
        HpInput::b(4, 3, 1, 1),
        HpInput::b(5, 3, 2, 1),
        HpInput::b(2, 0, 3, 0),
        // Pkg manifest: legacy 5-field, current 6-field, bad counts,
        // malformed sha, bad size, fits and verify edges.
        HpInput::m(1, 0, 0, 2, 0),
        HpInput::m(2, 3, 0, 2, 0),
        HpInput::m(2, 3, 0, 2, 1),
        HpInput::m(0, 3, 0, 0, 0),
        HpInput::m(3, 3, 0, 1, 0),
        HpInput::m(2, 2, 0, 3, 0),
        HpInput::m(2, 3, 2, 1, 0),
        HpInput::m(1, 0, 0, 0, 0),
        // Emu gate mirror.
        HpInput::e(0),
        HpInput::e(1),
        HpInput::e(3),
        HpInput::e(4),
    ]
}

fn hp_input_of_kind(g: &mut Source, kind: u8) -> HpInput {
    match kind {
        0 => HpInput::h(g.int(0u32..=5), g.int(0u32..=1), g.int(0u32..=5)),
        1 => HpInput::b(g.int(0u32..=5), g.int(0u32..=3), g.int(0u32..=3), g.int(0u32..=1)),
        2 => HpInput::m(
            g.int(0u32..=3),
            g.int(0u32..=4),
            g.int(0u32..=3),
            g.int(0u32..=3),
            g.int(0u32..=1),
        ),
        _ => HpInput::e(g.int(0u32..=5)),
    }
}

fn hp_input(g: &mut Source) -> HpInput {
    let kind = g.int(0u8..=3);
    hp_input_of_kind(g, kind)
}

fn gen_hp(g: &mut Source) -> HpCase {
    let mut inputs: Vec<HpInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = hp_witness_inputs(),
        1 => {
            for kind in 0u8..=3 {
                inputs.push(hp_input_of_kind(g, kind));
            }
        }
        2 => {
            inputs = vec![hp_input_of_kind(g, 0), hp_input_of_kind(g, 2), hp_input_of_kind(g, 1)];
        }
        3 => {
            let n = g.int(2usize..=HP_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(hp_input(g));
            }
        }
        _ => inputs.push(hp_input(g)),
    }
    inputs.truncate(HP_MAX_INPUTS);
    HpCase { inputs }
}

fn shrink_hp(c: &HpCase, visitor: &mut dyn FnMut(HpCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: HpCase, visitor: &mut dyn FnMut(HpCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(HpCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..8usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                3 => c.inputs[i].p3,
                4 => c.inputs[i].p4,
                5 => c.inputs[i].p5,
                6 => c.inputs[i].p6,
                _ => c.inputs[i].p7,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                3 => cand.inputs[i].p3 = 0,
                4 => cand.inputs[i].p4 = 0,
                5 => cand.inputs[i].p5 = 0,
                6 => cand.inputs[i].p6 = 0,
                _ => cand.inputs[i].p7 = 0,
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_hp(c: &HpCase, g: &mut Source) -> HpCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = hp_input(g);
    } else if m.inputs.len() < HP_MAX_INPUTS {
        m.inputs.push(hp_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogs_hash_pkg_manifest slice, shrinker/mutator attached.
pub fn hp_gen() -> impl ephyra::Gen<Value = HpCase> {
    gen_hp.with_shrink(shrink_hp).with_mutate(mutate_hp).boxed()
}

// ---- ls_shellsort_readdir slice (A2-1420, ROCK-78) ----

/// Upper bound on inputs per `LsCase` (witness bundle needs ~20).
pub const LS_MAX_INPUTS: usize = 40;

/// One A2-1388 scenario. `kind` selects:
///   0 Shellsort parity (p0 n_idx, p1 seed_idx, p2 name_mode,
///     p3 time_mode, p4 sort_idx: 0 plain, 1 -r, 2 -t, 3 -t -r)
///   1 `mx_readdir_names` (p0 seed_idx, p1 nblocks_idx, p2 sparse_mode,
///     p3 name_mode, p4 early_stop_idx, p5 size_mode)
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct LsInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl LsInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> LsInput {
        LsInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
    fn s(n: u32, seed: u32, names: u32, times: u32, sort: u32) -> LsInput {
        LsInput::new(0, n, seed, names, times, sort, 0, 0, 0)
    }
    fn r(seed: u32, blocks: u32, sparse: u32, names: u32, stop: u32, size: u32) -> LsInput {
        LsInput::new(1, seed, blocks, sparse, names, stop, size, 0, 0)
    }
}

pub const LS_NS: [u32; 6] = [0, 1, 2, 17, 64, 200];
pub const LS_SEEDS: [u32; 4] = [1, 7, 42, 99];
pub const LS_TIMEMODS: [u32; 3] = [1, 3, 1000];
pub const LS_BLOCKS: [u32; 4] = [0, 1, 2, 3];
pub const LS_STOPS: [u32; 3] = [0, 1, 3];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct LsCase {
    pub inputs: Vec<LsInput>,
}

impl LsCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= LS_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 5 && i.p1 <= 3 && i.p2 <= 1 && i.p3 <= 2 && i.p4 <= 3,
                1 => i.p0 <= 3 && i.p1 <= 3 && i.p2 <= 2 && i.p3 <= 1 && i.p4 <= 2 && i.p5 <= 2,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 9
            + self
                .inputs
                .iter()
                .map(|i| {
                    ((i.p0 % 64) + (i.p1 % 64) + (i.p2 % 64) + (i.p3 % 64) + (i.p4 % 64)
                        + (i.p5 % 64) + (i.p6 % 64) + (i.p7 % 64)) as u64
                })
                .sum::<u64>()
    }
}

/// One tripwire per `ls_shellsort_readdir::LS_MUTATIONS` family.
pub fn ls_witness_inputs() -> Vec<LsInput> {
    vec![
        // Shellsort: all four modes, empty/singleton, a 200-entry tail
        // past the old 128 boundary, duplicate names and timestamps.
        LsInput::s(5, 1, 0, 2, 0),
        LsInput::s(5, 1, 0, 2, 1),
        LsInput::s(5, 1, 0, 2, 2),
        LsInput::s(5, 1, 0, 2, 3),
        LsInput::s(0, 0, 0, 0, 0),
        LsInput::s(1, 2, 1, 1, 2),
        LsInput::s(4, 3, 0, 1, 2),
        LsInput::s(4, 0, 1, 0, 3),
        LsInput::s(3, 2, 1, 1, 0),
        // Readdir: dense, sparse holes, boundary names, early stop,
        // partial trailing slot, empty directory.
        LsInput::r(1, 2, 0, 0, 0, 0),
        LsInput::r(1, 2, 1, 0, 0, 0),
        LsInput::r(2, 3, 2, 0, 0, 0),
        LsInput::r(0, 1, 0, 1, 0, 0),
        LsInput::r(3, 2, 0, 0, 1, 0),
        LsInput::r(1, 2, 0, 0, 0, 1),
        LsInput::r(1, 0, 0, 0, 0, 0),
        LsInput::r(2, 1, 0, 1, 2, 1),
    ]
}

fn ls_input_of_kind(g: &mut Source, kind: u8) -> LsInput {
    match kind {
        0 => LsInput::s(
            g.int(0u32..=5),
            g.int(0u32..=3),
            g.int(0u32..=1),
            g.int(0u32..=2),
            g.int(0u32..=3),
        ),
        _ => LsInput::r(
            g.int(0u32..=3),
            g.int(0u32..=3),
            g.int(0u32..=2),
            g.int(0u32..=1),
            g.int(0u32..=2),
            g.int(0u32..=2),
        ),
    }
}

fn ls_input(g: &mut Source) -> LsInput {
    let kind = g.int(0u8..=1);
    ls_input_of_kind(g, kind)
}

fn gen_ls(g: &mut Source) -> LsCase {
    let mut inputs: Vec<LsInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = ls_witness_inputs(),
        1 => {
            for kind in 0u8..=1 {
                inputs.push(ls_input_of_kind(g, kind));
            }
        }
        2 => {
            inputs = vec![ls_input_of_kind(g, 0), ls_input_of_kind(g, 1), ls_input_of_kind(g, 0)];
        }
        3 => {
            let n = g.int(2usize..=LS_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(ls_input(g));
            }
        }
        _ => inputs.push(ls_input(g)),
    }
    inputs.truncate(LS_MAX_INPUTS);
    LsCase { inputs }
}

fn shrink_ls(c: &LsCase, visitor: &mut dyn FnMut(LsCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: LsCase, visitor: &mut dyn FnMut(LsCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(LsCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..8usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                3 => c.inputs[i].p3,
                4 => c.inputs[i].p4,
                5 => c.inputs[i].p5,
                6 => c.inputs[i].p6,
                _ => c.inputs[i].p7,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                3 => cand.inputs[i].p3 = 0,
                4 => cand.inputs[i].p4 = 0,
                5 => cand.inputs[i].p5 = 0,
                6 => cand.inputs[i].p6 = 0,
                _ => cand.inputs[i].p7 = 0,
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_ls(c: &LsCase, g: &mut Source) -> LsCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = ls_input(g);
    } else if m.inputs.len() < LS_MAX_INPUTS {
        m.inputs.push(ls_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the ls_shellsort_readdir slice, shrinker/mutator attached.
pub fn ls_gen() -> impl ephyra::Gen<Value = LsCase> {
    gen_ls.with_shrink(shrink_ls).with_mutate(mutate_ls).boxed()
}

// ---- cogs_phasec_stepb_contract slice (A2-1439, ROCK-81) ----

/// Upper bound on inputs per `PsCase`.
pub const PS_MAX_INPUTS: usize = 16;

/// One Step B contract check axis:
///   0 `bench-cogs-phase-c.py` `summarize_step_b` behavior,
///   1 workstation-image six-caller tool list,
///   2 `test-cogs-callers.py` append-style needles.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PsInput {
    pub kind: u8,
}

impl PsInput {
    fn new(kind: u8) -> PsInput {
        PsInput { kind }
    }
}

pub const PS_KINDS: [u8; 3] = [0, 1, 2];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PsCase {
    pub inputs: Vec<PsInput>,
}

impl PsCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= PS_MAX_INPUTS
            && self.inputs.iter().all(|i| i.kind <= 2)
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 + self.inputs.iter().map(|i| i.kind as u64).sum::<u64>()
    }
}

/// One tripwire per `cogs_phasec_stepb_contract::PS_MUTATIONS` family.
pub fn ps_witness_inputs() -> Vec<PsInput> {
    vec![PsInput::new(0), PsInput::new(1), PsInput::new(2)]
}

fn ps_input(g: &mut Source) -> PsInput {
    PsInput::new(*g.pick(&PS_KINDS))
}

fn gen_ps(g: &mut Source) -> PsCase {
    let mut inputs: Vec<PsInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = ps_witness_inputs(),
        1 => {
            for k in PS_KINDS {
                inputs.push(PsInput::new(k));
            }
        }
        2 => {
            let n = g.int(2usize..=PS_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(ps_input(g));
            }
        }
        3 => {
            inputs = vec![ps_input(g), ps_input(g)];
        }
        _ => {
            let n = g.int(1usize..=PS_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(ps_input(g));
            }
        }
    }
    inputs.truncate(PS_MAX_INPUTS);
    PsCase { inputs }
}

fn shrink_ps(c: &PsCase, visitor: &mut dyn FnMut(PsCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: PsCase, visitor: &mut dyn FnMut(PsCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(PsCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        if c.inputs[i].kind == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[i].kind = 0;
        try_visit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_ps(c: &PsCase, g: &mut Source) -> PsCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = ps_input(g);
    } else if m.inputs.len() < PS_MAX_INPUTS {
        m.inputs.push(ps_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogs_phasec_stepb_contract slice, shrinker/mutator attached.
pub fn ps_gen() -> impl ephyra::Gen<Value = PsCase> {
    gen_ps.with_shrink(shrink_ps).with_mutate(mutate_ps).boxed()
}

// ---- bench_cmd_audit_contract slice (A2-1445, ROCK-82) ----

/// Upper bound on inputs per `BcCase`.
pub const BC_MAX_INPUTS: usize = 16;

/// One `bench-cmd-audit.py` contract check axis:
///   0 classification + summary accounting + Markdown,
///   1 exit-code / transport guards (no default transport, serial guard),
///   2 report shape (required keys, sorted keys, deterministic reruns).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BcInput {
    pub kind: u8,
}

impl BcInput {
    fn new(kind: u8) -> BcInput {
        BcInput { kind }
    }
}

pub const BC_KINDS: [u8; 3] = [0, 1, 2];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BcCase {
    pub inputs: Vec<BcInput>,
}

impl BcCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= BC_MAX_INPUTS
            && self.inputs.iter().all(|i| i.kind <= 2)
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 + self.inputs.iter().map(|i| i.kind as u64).sum::<u64>()
    }
}

/// One tripwire per `bench_cmd_audit_contract::BC_MUTATIONS` family.
pub fn bc_witness_inputs() -> Vec<BcInput> {
    vec![BcInput::new(0), BcInput::new(1), BcInput::new(2)]
}

fn bc_input(g: &mut Source) -> BcInput {
    BcInput::new(*g.pick(&BC_KINDS))
}

fn gen_bc(g: &mut Source) -> BcCase {
    let mut inputs: Vec<BcInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = bc_witness_inputs(),
        1 => {
            for k in BC_KINDS {
                inputs.push(BcInput::new(k));
            }
        }
        2 => {
            let n = g.int(2usize..=BC_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(bc_input(g));
            }
        }
        3 => {
            inputs = vec![bc_input(g), bc_input(g)];
        }
        _ => {
            let n = g.int(1usize..=BC_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(bc_input(g));
            }
        }
    }
    inputs.truncate(BC_MAX_INPUTS);
    BcCase { inputs }
}

fn shrink_bc(c: &BcCase, visitor: &mut dyn FnMut(BcCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: BcCase, visitor: &mut dyn FnMut(BcCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(BcCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        if c.inputs[i].kind == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[i].kind = 0;
        try_visit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_bc(c: &BcCase, g: &mut Source) -> BcCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = bc_input(g);
    } else if m.inputs.len() < BC_MAX_INPUTS {
        m.inputs.push(bc_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the bench_cmd_audit_contract slice, shrinker/mutator attached.
pub fn bc_gen() -> impl ephyra::Gen<Value = BcCase> {
    gen_bc.with_shrink(shrink_bc).with_mutate(mutate_bc).boxed()
}

// ---- vfs_mount_fallback slice (A2-1459, ROCK-83) ----

/// Upper bound on inputs per `VfCase` (witness bundle needs 54).
pub const VF_MAX_INPUTS: usize = 64;

/// One mount-routing scenario. `p0` is the /mnt slot unit (0 unmounted),
/// `p1` the /home slot unit (0 unmounted), `p2` the selector into
/// `vfs_mount_fallback::VF_PATHS`, `p3` the root slot unit.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct VfInput {
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
}

impl VfInput {
    fn new(p0: u32, p1: u32, p2: u32, p3: u32) -> VfInput {
        VfInput { p0, p1, p2, p3 }
    }
}

pub const VF_MNT_UNITS: [u32; 4] = [0, 2, 3, 4];
pub const VF_HOME_UNITS: [u32; 4] = [0, 5, 6, 7];
pub const VF_ROOT_UNITS: [u32; 3] = [1, 2, 3];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct VfCase {
    pub inputs: Vec<VfInput>,
}

impl VfCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= VF_MAX_INPUTS
            && self.inputs.iter().all(|i| {
                i.p0 <= 4 && i.p1 <= 7 && i.p2 <= 15 && i.p3 <= 3
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64
            + self.inputs.iter().map(|i| (i.p0 + i.p1 + i.p2 + i.p3) as u64).sum::<u64>()
    }
}

/// One tripwire per `vfs_mount_fallback::VF_MUTATIONS` family.
pub fn vf_witness_inputs() -> Vec<VfInput> {
    let mut v: Vec<VfInput> = Vec::new();
    // Every selector with both points mounted, then both unmounted.
    for sel in 0u32..16 {
        v.push(VfInput::new(2, 5, sel, 1));
    }
    for sel in 0u32..16 {
        v.push(VfInput::new(0, 0, sel, 1));
    }
    // One point mounted, the other not, over the routing selectors.
    for sel in [2u32, 3, 4, 5, 6, 7, 8, 9, 10, 11, 15] {
        v.push(VfInput::new(3, 0, sel, 1));
        v.push(VfInput::new(0, 6, sel, 1));
    }
    v
}

fn vf_input(g: &mut Source) -> VfInput {
    VfInput::new(
        *g.pick(&VF_MNT_UNITS),
        *g.pick(&VF_HOME_UNITS),
        g.int(0u32..16),
        *g.pick(&VF_ROOT_UNITS),
    )
}

fn gen_vf(g: &mut Source) -> VfCase {
    let mut inputs: Vec<VfInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = vf_witness_inputs(),
        1 => {
            for sel in 0u32..16 {
                inputs.push(VfInput::new(*g.pick(&VF_MNT_UNITS), *g.pick(&VF_HOME_UNITS), sel, *g.pick(&VF_ROOT_UNITS)));
            }
        }
        2 => {
            let n = g.int(2usize..=VF_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(vf_input(g));
            }
        }
        3 => {
            inputs = vec![vf_input(g), vf_input(g)];
        }
        _ => {
            let n = g.int(1usize..=VF_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(vf_input(g));
            }
        }
    }
    inputs.truncate(VF_MAX_INPUTS);
    VfCase { inputs }
}

fn shrink_vf(c: &VfCase, visitor: &mut dyn FnMut(VfCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: VfCase, visitor: &mut dyn FnMut(VfCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(VfCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                _ => c.inputs[i].p3,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                _ => cand.inputs[i].p3 = 1,
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_vf(c: &VfCase, g: &mut Source) -> VfCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = vf_input(g);
    } else if m.inputs.len() < VF_MAX_INPUTS {
        m.inputs.push(vf_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the vfs_mount_fallback slice, shrinker/mutator attached.
pub fn vf_gen() -> impl ephyra::Gen<Value = VfCase> {
    gen_vf.with_shrink(shrink_vf).with_mutate(mutate_vf).boxed()
}

// ---- verbose_boot_rc_conf slice (A2-1462, ROCK-84) ----

/// Upper bound on inputs per `VbCase`.
pub const VB_MAX_INPUTS: usize = 40;

/// The number of `rc_conf.h` parse cases in the slice's table.
pub const VB_RC_CASE_COUNT: usize = 24;

/// One verbose-boot contract scenario:
///   kind 0: `p0` = index into the rc_conf parse-case table;
///   kind 1: `p0` = s_ninodes, `p1` = arg[4] (VFS bank), `p2` = arg[5]
///           (tmpfs bank), `p3` = clean flag.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct VbInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
}

impl VbInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> VbInput {
        VbInput { kind, p0, p1, p2, p3 }
    }
}

pub const VB_NINODES: [u32; 6] = [0, 1, 0x00FF, 0x0100, 0x1234, 0xFFFF];
pub const VB_BANKS: [u32; 5] = [0, 0x02, 0x53, 0x54, 0xFF];
pub const VB_CLEAN: [u32; 2] = [0, 1];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct VbCase {
    pub inputs: Vec<VbInput>,
}

impl VbCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= VB_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => (i.p0 as usize) < VB_RC_CASE_COUNT && i.p1 == 0 && i.p2 == 0 && i.p3 == 0,
                1 => i.p0 <= 0xFFFF && i.p1 <= 0xFF && i.p2 <= 0xFF && i.p3 <= 1,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64
            + self.inputs.iter().map(|i| (i.kind as u64) + i.p0 as u64 + i.p1 as u64 + i.p2 as u64 + i.p3 as u64).sum::<u64>()
    }
}

/// One tripwire per `verbose_boot_rc_conf::VB_MUTATIONS` family.
pub fn vb_witness_inputs() -> Vec<VbInput> {
    let mut v: Vec<VbInput> = Vec::new();
    for case in 0..VB_RC_CASE_COUNT as u32 {
        v.push(VbInput::new(0, case, 0, 0, 0));
    }
    for nino in VB_NINODES {
        v.push(VbInput::new(1, nino, 0x53, 0xFF, 1));
    }
    for (vfs, tmp, clean) in [
        (0x02u32, 0x00u32, 0u32),
        (0xFF, 0x53, 1),
        (0x54, 0xFF, 0),
        (0x53, 0x54, 1),
    ] {
        v.push(VbInput::new(1, 0x1234, vfs, tmp, clean));
    }
    v
}

fn vb_input(g: &mut Source) -> VbInput {
    if g.int(0u32..2) == 0 {
        VbInput::new(0, g.int(0u32..VB_RC_CASE_COUNT as u32), 0, 0, 0)
    } else {
        VbInput::new(
            1,
            *g.pick(&VB_NINODES),
            *g.pick(&VB_BANKS),
            *g.pick(&VB_BANKS),
            *g.pick(&VB_CLEAN),
        )
    }
}

fn gen_vb(g: &mut Source) -> VbCase {
    let mut inputs: Vec<VbInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = vb_witness_inputs(),
        1 => {
            for case in 0..VB_RC_CASE_COUNT as u32 {
                inputs.push(VbInput::new(0, case, 0, 0, 0));
            }
        }
        2 => {
            let n = g.int(2usize..=VB_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(vb_input(g));
            }
        }
        3 => {
            inputs = vec![vb_input(g), vb_input(g)];
        }
        _ => {
            let n = g.int(1usize..=VB_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(vb_input(g));
            }
        }
    }
    inputs.truncate(VB_MAX_INPUTS);
    VbCase { inputs }
}

fn shrink_vb(c: &VbCase, visitor: &mut dyn FnMut(VbCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: VbCase, visitor: &mut dyn FnMut(VbCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(VbCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        if c.inputs[i].kind == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[i].kind = 0;
        cand.inputs[i].p0 = 0;
        cand.inputs[i].p1 = 0;
        cand.inputs[i].p2 = 0;
        cand.inputs[i].p3 = 0;
        try_visit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_vb(c: &VbCase, g: &mut Source) -> VbCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = vb_input(g);
    } else if m.inputs.len() < VB_MAX_INPUTS {
        m.inputs.push(vb_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the verbose_boot_rc_conf slice, shrinker/mutator attached.
pub fn vb_gen() -> impl ephyra::Gen<Value = VbCase> {
    gen_vb.with_shrink(shrink_vb).with_mutate(mutate_vb).boxed()
}

// ---- a2xterm_mock_x11_spans slice (A2-1464, ROCK-85) ----

/// Upper bound on inputs per `XmCase` (witness bundle needs ~30).
pub const XM_MAX_INPUTS: usize = 48;

/// One a2xterm mock-X11 scenario:
///   kind 0 (span assembly): `p0/p2/p4` = span start columns, `p1/p3/p5` =
///   span lengths (0 = no such span; text i is ('a'+i) repeated), `p6` =
///   1 draws the spans in reverse order, `p7` = cell row;
///   kind 1 (exit trigger): `p0` = marker split (1..4), `p1` = 1 draws the
///   tail span first, `p2` = cell row, `p3` = 1 drops the marker's last
///   character (the marker must never fire).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct XmInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl XmInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> XmInput {
        XmInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

pub const XM_COLS: [u32; 9] = [0, 4, 10, 20, 40, 60, 70, 76, 79];
pub const XM_LENS: [u32; 6] = [0, 1, 5, 10, 20, 40];
pub const XM_SPLITS: [u32; 4] = [1, 2, 3, 4];
pub const XM_ROWS: [u32; 2] = [0, 1];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct XmCase {
    pub inputs: Vec<XmInput>,
}

impl XmCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= XM_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 79 && i.p1 <= 40 && i.p2 <= 79 && i.p3 <= 40
                    && i.p4 <= 79 && i.p5 <= 40 && i.p6 <= 1 && i.p7 <= 1,
                1 => (1..=4).contains(&i.p0) && i.p1 <= 1 && i.p2 <= 1 && i.p3 <= 1
                    && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64
            + self.inputs.iter().map(|i| {
                (i.kind as u64) + i.p0 as u64 + i.p1 as u64 + i.p2 as u64 + i.p3 as u64
                    + i.p4 as u64 + i.p5 as u64 + i.p6 as u64 + i.p7 as u64
            }).sum::<u64>()
    }
}

/// One tripwire per `a2xterm_mock_x11_spans::XM_MUTATIONS` family.
pub fn xm_witness_inputs() -> Vec<XmInput> {
    let mut v: Vec<XmInput> = Vec::new();
    // Span assembly corners: overlap, right clamp, out of order, row 1.
    v.push(XmInput::new(0, 0, 40, 10, 40, 20, 40, 0, 0));
    v.push(XmInput::new(0, 60, 40, 70, 40, 76, 40, 0, 0));
    v.push(XmInput::new(0, 0, 40, 10, 40, 20, 40, 1, 0));
    v.push(XmInput::new(0, 0, 5, 5, 5, 10, 5, 0, 1));
    v.push(XmInput::new(0, 79, 1, 79, 40, 0, 0, 1, 0));
    v.push(XmInput::new(0, 4, 5, 4, 5, 4, 5, 0, 0));
    v.push(XmInput::new(0, 0, 1, 0, 0, 0, 0, 0, 0));
    v.push(XmInput::new(0, 20, 20, 0, 20, 40, 20, 0, 0));
    // Exit trigger: every split, both draw orders, both rows.
    for split in XM_SPLITS {
        for order in [0u32, 1] {
            for row in XM_ROWS {
                v.push(XmInput::new(1, split, order, row, 0, 0, 0, 0, 0));
            }
        }
    }
    // The incomplete marker must never fire.
    for split in [2u32, 3] {
        v.push(XmInput::new(1, split, 0, 0, 1, 0, 0, 0, 0));
    }
    v
}

fn xm_input(g: &mut Source) -> XmInput {
    if g.int(0u32..2) == 0 {
        XmInput::new(
            0,
            *g.pick(&XM_COLS),
            *g.pick(&XM_LENS),
            *g.pick(&XM_COLS),
            *g.pick(&XM_LENS),
            *g.pick(&XM_COLS),
            *g.pick(&XM_LENS),
            *g.pick(&[0u32, 1]),
            *g.pick(&XM_ROWS),
        )
    } else {
        XmInput::new(
            1,
            *g.pick(&XM_SPLITS),
            *g.pick(&[0u32, 1]),
            *g.pick(&XM_ROWS),
            *g.pick(&[0u32, 1]),
            0,
            0,
            0,
            0,
        )
    }
}

fn gen_xm(g: &mut Source) -> XmCase {
    let mut inputs: Vec<XmInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = xm_witness_inputs(),
        1 => {
            for split in XM_SPLITS {
                inputs.push(XmInput::new(1, split, 0, 0, 0, 0, 0, 0, 0));
            }
        }
        2 => {
            let n = g.int(2usize..=XM_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(xm_input(g));
            }
        }
        3 => {
            inputs = vec![xm_input(g), xm_input(g)];
        }
        _ => {
            let n = g.int(1usize..=XM_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(xm_input(g));
            }
        }
    }
    inputs.truncate(XM_MAX_INPUTS);
    XmCase { inputs }
}

fn shrink_xm(c: &XmCase, visitor: &mut dyn FnMut(XmCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: XmCase, visitor: &mut dyn FnMut(XmCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(XmCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                _ => c.inputs[i].p3,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                _ => cand.inputs[i].p3 = 0,
            }
            if !cand.in_support() {
                continue;
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_xm(c: &XmCase, g: &mut Source) -> XmCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = xm_input(g);
    } else if m.inputs.len() < XM_MAX_INPUTS {
        m.inputs.push(xm_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2xterm_mock_x11_spans slice, shrinker/mutator attached.
pub fn xm_gen() -> impl ephyra::Gen<Value = XmCase> {
    gen_xm.with_shrink(shrink_xm).with_mutate(mutate_xm).boxed()
}

// ---- ansi_color_remote slice (A2-1472, ROCK-86) ----

/// Upper bound on inputs per `AncCase` (witness bundle needs ~40).
pub const ANC_MAX_INPUTS: usize = 48;

/// One ansi_color_remote scenario:
///   kind 0 (a2xterm SGR): `p0` = number of SGR codes (0..4), `p1..p4` =
///   the codes, `p5` = suffix (0 = 'A' only, 1 = 'A' ESC[m 'B',
///   2 = 'A' ESC[0m 'B', 3 = 'A' ESC[p6m 'B'), `p7` unused (0);
///   kind 1 (color gate resolve): `p0` = mode (0 auto, 1 always, 2 never),
///   `p1` = tty, `p2` = TERM index (see `ANC_TERMS`/NULL), `p3` = NO_COLOR;
///   kind 2 (color gate parse): `p0` = 3, `p1` = value index (see
///   `ANC_PARSE_VALUES`); `p2..p7` must be 0;
///   kind 3 (AllocColor): `p0/p1/p2` = r/g/b bytes, rest 0.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AncInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl AncInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> AncInput {
        AncInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

/// TERM strings by index; index 16 is NULL.
pub const ANC_TERMS: [&str; 16] = [
    "", "xterm", "xterm-256color", "vt100", "vt220", "ansi", "screen", "tmux-3a",
    "linux", "dumb", "unknown-xyz", "st-25", "rxvt-unicode", "alacritty", "kitty", "cygwin",
];
/// Parse values by index; index 0 is NULL.
pub const ANC_PARSE_VALUES: [&str; 11] = [
    "", "", "auto", "always", "yes", "force", "never", "no", "none", "bogus", "ALWAYS",
];
pub const ANC_SGR_CODES: [u32; 16] = [0, 1, 22, 30, 31, 32, 37, 39, 40, 41, 47, 49, 90, 38, 5, 99];

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AncCase {
    pub inputs: Vec<AncInput>,
}

impl AncCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= ANC_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 4 && i.p5 <= 3 && i.p7 == 0
                    && [i.p1, i.p2, i.p3, i.p4, i.p6].iter().all(|c| *c <= 255),
                1 => i.p0 <= 2 && i.p1 <= 1 && i.p2 <= 16 && i.p3 <= 1
                    && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                2 => i.p0 == 3 && i.p1 <= 10 && i.p2 == 0 && i.p3 == 0
                    && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                3 => i.p0 <= 255 && i.p1 <= 255 && i.p2 <= 255
                    && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64
            + self.inputs.iter().map(|i| {
                (i.kind as u64) + i.p0 as u64 + i.p1 as u64 + i.p2 as u64 + i.p3 as u64
                    + i.p4 as u64 + i.p5 as u64 + i.p6 as u64 + i.p7 as u64
            }).sum::<u64>()
    }
}

/// One tripwire per `ansi_color_remote::ANC_MUTATIONS` family.
pub fn anc_witness_inputs() -> Vec<AncInput> {
    let mut v: Vec<AncInput> = Vec::new();
    let sgr: [(u32, [u32; 4], u32, u32); 12] = [
        (0, [0, 0, 0, 0], 0, 0),
        (1, [32, 0, 0, 0], 0, 0),
        (1, [47, 0, 0, 0], 0, 0),
        (1, [1, 0, 0, 0], 0, 0),
        (2, [32, 44, 0, 0], 0, 0),
        (3, [1, 32, 44, 0], 0, 0),
        (3, [1, 32, 22, 0], 0, 0),
        (2, [35, 46, 39, 0], 0, 0),
        (2, [35, 46, 41, 49], 0, 0),
        (2, [38, 99, 0, 0], 0, 0),
        (1, [90, 0, 0, 0], 0, 0),
        (1, [37, 0, 0, 0], 1, 0),
    ];
    for (n, codes, suf, extra) in sgr {
        v.push(AncInput::new(0, n, codes[0], codes[1], codes[2], codes[3], suf, extra, 0));
    }
    v.push(AncInput::new(0, 2, 1, 32, 0, 0, 2, 0, 0));
    v.push(AncInput::new(0, 2, 1, 32, 0, 0, 3, 22, 0));
    v.push(AncInput::new(0, 2, 1, 32, 0, 0, 3, 39, 0));
    v.push(AncInput::new(0, 1, 0, 0, 0, 0, 3, 31, 0));
    let gate: [(u32, u32, u32, u32); 10] = [
        (0, 1, 1, 0), (0, 1, 1, 1), (0, 0, 1, 0), (0, 1, 9, 0), (0, 1, 0, 0),
        (0, 1, 16, 0), (0, 1, 3, 0), (1, 0, 9, 1), (2, 1, 1, 0), (0, 1, 10, 0),
    ];
    for (m, tty, term, nc) in gate {
        v.push(AncInput::new(1, m, tty, term, nc, 0, 0, 0, 0));
    }
    for idx in 0..=10u32 {
        v.push(AncInput::new(2, 3, idx, 0, 0, 0, 0, 0, 0));
    }
    for (r, g, b) in [(0, 0, 0), (255, 0, 0), (0, 205, 0), (205, 205, 0), (0, 0, 238), (229, 229, 229), (12, 34, 56)] {
        v.push(AncInput::new(3, r, g, b, 0, 0, 0, 0, 0));
    }
    v
}

fn anc_input(g: &mut Source) -> AncInput {
    match g.int(0u32..4) {
        0 => {
            let n = g.int(0u32..5);
            let suf = g.int(0u32..4);
            let c1 = *g.pick(&ANC_SGR_CODES);
            let c2 = *g.pick(&ANC_SGR_CODES);
            let c3 = *g.pick(&ANC_SGR_CODES);
            let c4 = *g.pick(&ANC_SGR_CODES);
            let c5 = *g.pick(&ANC_SGR_CODES);
            AncInput::new(0, n, c1, c2, c3, c4, suf, c5, 0)
        }
        1 => AncInput::new(1, g.int(0u32..3), g.int(0u32..2), g.int(0u32..17), g.int(0u32..2), 0, 0, 0, 0),
        2 => AncInput::new(2, 3, g.int(0u32..11), 0, 0, 0, 0, 0, 0),
        _ => AncInput::new(3, g.int(0u32..256), g.int(0u32..256), g.int(0u32..256), 0, 0, 0, 0, 0),
    }
}

fn gen_anc(g: &mut Source) -> AncCase {
    let mut inputs: Vec<AncInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = anc_witness_inputs(),
        1 => {
            for idx in 0..=10u32 {
                inputs.push(AncInput::new(2, 3, idx, 0, 0, 0, 0, 0, 0));
            }
        }
        2 => {
            let n = g.int(2usize..=ANC_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(anc_input(g));
            }
        }
        3 => {
            inputs = vec![anc_input(g), anc_input(g)];
        }
        _ => {
            let n = g.int(1usize..=ANC_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(anc_input(g));
            }
        }
    }
    inputs.truncate(ANC_MAX_INPUTS);
    AncCase { inputs }
}

fn shrink_anc(c: &AncCase, visitor: &mut dyn FnMut(AncCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: AncCase, visitor: &mut dyn FnMut(AncCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(AncCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                _ => c.inputs[i].p3,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                _ => cand.inputs[i].p3 = 0,
            }
            if !cand.in_support() {
                continue;
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_anc(c: &AncCase, g: &mut Source) -> AncCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = anc_input(g);
    } else if m.inputs.len() < ANC_MAX_INPUTS {
        m.inputs.push(anc_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the ansi_color_remote slice, shrinker/mutator attached.
pub fn anc_gen() -> impl ephyra::Gen<Value = AncCase> {
    gen_anc.with_shrink(shrink_anc).with_mutate(mutate_anc).boxed()
}

// ---- top_coproc_panel slice (A2-1475, ROCK-87) ----

/// Upper bound on inputs per `TpcCase` (witness bundle needs ~36).
pub const TPC_MAX_INPUTS: usize = 48;

/// One top_coproc_panel scenario:
///   kind 0 (fixed rows): `p0` = row (0 HW, 1 Slots, 2 Mem, 3 Timer);
///   HW: `p1` = hw NULL, `p2` = caps, `p3` = ver, `p4` = drivers;
///   Slots: `p1` = hw NULL, `p2`/`p3` = slot classes 0..3 / 4..7 packed
///   as nibbles; Mem: `p1` = sys NULL, `p2..p6` = banks_total, banks_free,
///   banks_lazy, pool_total, pool_free; Timer: `p1` = tick mode;
///   kind 1 (Net row): `p0` = hw NULL, `p1` = caps, `p2`/`p3` = slot
///   nibbles, `p4` = link_state, `p5` = irqs, `p6` = rx, `p7` = ovr |
///   drop<<8 (each <= 255);
///   kind 2 (CoGS row): `p0` = state (0..5, 6 = unknown default),
///   `p1` = link, `p2..p5` = ip, `p6` = rssi byte, `p7` = heap_kb |
///   sockets<<16 (heap <= 65535, sockets <= 255);
///   kind 3 (CoGS detail row): `p0` = have-flags (temp=1, supply=2,
///   uptime=4), `p1` = temp_dc bit pattern (i16), `p2` = supply_mv,
///   `p3` = uptime_s;
///   kind 4 (STATUS parse): `p0` = len (0..20), `p1` = payload seed
///   (byte i = (seed + 29*i) & 0xFF);
///   kind 5 (real top.c fixture): `p0` = scenario (0 present, 1 absent,
///   2 busy, 3 timeout, 4 noop3), `p1` = args (0 = `-c -n 1`, 1 = `-n 1`,
///   2 = `-Z`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TpcInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl TpcInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> TpcInput {
        TpcInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TpcCase {
    pub inputs: Vec<TpcInput>,
}

impl TpcCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= TPC_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 3 && [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().all(|v| *v <= 65535),
                1 => i.p0 <= 1 && i.p1 <= 255 && i.p4 <= 3 && i.p5 <= 99999 && i.p6 <= 99999 && i.p7 <= 65535,
                2 => i.p0 <= 6 && i.p1 <= 255 && [i.p2, i.p3, i.p4, i.p5, i.p6].iter().all(|v| *v <= 255)
                    && (i.p7 & 0xFFFF) <= 65535 && (i.p7 >> 16) <= 255,
                3 => i.p0 <= 7 && i.p1 <= 65535 && i.p2 <= 99999 && i.p3 <= 999999
                    && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                4 => i.p0 <= 20 && i.p1 <= 255 && i.p2 == 0 && i.p3 == 0
                    && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                5 => i.p0 <= 4 && i.p1 <= 2 && i.p2 == 0 && i.p3 == 0
                    && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64
            + self.inputs.iter().map(|i| {
                (i.kind as u64) + i.p0 as u64 + i.p1 as u64 + i.p2 as u64 + i.p3 as u64
                    + i.p4 as u64 + i.p5 as u64 + i.p6 as u64 + i.p7 as u64
            }).sum::<u64>()
    }
}

/// One tripwire per `top_coproc_panel::TPC_MUTATIONS` family.
pub fn tpc_witness_inputs() -> Vec<TpcInput> {
    let mut v: Vec<TpcInput> = Vec::new();
    // HW row: full caps, none, NULL map, unknown high bits.
    v.push(TpcInput::new(0, 0, 0, 0x3F, 1, 3, 0, 0, 0));
    v.push(TpcInput::new(0, 0, 0, 0x00, 1, 0, 0, 0, 0));
    v.push(TpcInput::new(0, 0, 1, 0, 0, 0, 0, 0, 0));
    v.push(TpcInput::new(0, 0, 0, 0xC1, 2, 5, 0, 0, 0));
    v.push(TpcInput::new(0, 0, 0, 0x08, 1, 1, 0, 0, 0));
    // Slots row: published set, unknown class, none, NULL.
    // nibbles slots0..3 in p2 (slot0 low), slots4..7 in p3.
    let slots = |s: [u32; 8]| (s[0] | s[1] << 4 | s[2] << 8 | s[3] << 12, s[4] | s[5] << 4 | s[6] << 8 | s[7] << 12);
    let (lo, hi) = slots([0, 3, 0, 9, 1, 2, 0, 3]);
    v.push(TpcInput::new(0, 1, 0, lo, hi, 0, 0, 0, 0));
    let (lo, hi) = slots([0, 0, 0, 0, 0, 0, 0, 0]);
    v.push(TpcInput::new(0, 1, 0, lo, hi, 0, 0, 0, 0));
    v.push(TpcInput::new(0, 1, 1, 0, 0, 0, 0, 0, 0));
    // Mem row: golden, NULL, pool>total clamp, free+lazy>total clamp.
    v.push(TpcInput::new(0, 2, 0, 48, 10, 2, 8, 5, 0));
    v.push(TpcInput::new(0, 2, 1, 0, 0, 0, 0, 0, 0));
    v.push(TpcInput::new(0, 2, 0, 10, 20, 5, 40, 3, 0));
    // Timer row: every mode class.
    for m in [0u32, 1, 2, 3, 4] {
        v.push(TpcInput::new(0, 3, m, 0, 0, 0, 0, 0, 0));
    }
    // Net row: golden, inactive, unavailable/NULL, no w5100.
    let (lo, hi) = slots([0, 0, 0, 0, 0, 2, 0, 0]);
    v.push(TpcInput::new(1, 0, 0x11, lo, hi, 0, 10, 42, 1 | 2 << 8));
    v.push(TpcInput::new(1, 0, 0x11, lo, hi, 1, 0, 0, 0));
    v.push(TpcInput::new(1, 1, 0, 0, 0, 2, 0, 0, 0));
    v.push(TpcInput::new(1, 0, 0x01, 0, 0, 3, 7, 9, 3 | 4 << 8));
    // CoGS row: every state plus unknown link/state defaults.
    for st in 0..=6u32 {
        v.push(TpcInput::new(2, st, 2, 10, 42, 0, 23, 204, 212 | 1 << 16));
    }
    v.push(TpcInput::new(2, 5, 0, 0, 0, 0, 0, 0, 0));
    v.push(TpcInput::new(2, 5, 1, 192, 168, 1, 2, 255, 0));
    // Detail row: full, negative temp only, none.
    v.push(TpcInput::new(3, 7, 412, 5012, 123, 0, 0, 0, 0));
    v.push(TpcInput::new(3, 1, ((-35i32) as u16) as u32, 0, 0, 0, 0, 0, 0));
    v.push(TpcInput::new(3, 0, 0, 0, 0, 0, 0, 0, 0));
    // Parse: short rejects, 9/11/17 shapes.
    for (len, seed) in [(0u32, 7u32), (5, 7), (8, 7), (9, 7), (11, 7), (17, 7), (20, 200)] {
        v.push(TpcInput::new(4, len, seed, 0, 0, 0, 0, 0, 0));
    }
    // Fixture: every scenario with -c, batch without, usage.
    for sc in 0..=4u32 {
        v.push(TpcInput::new(5, sc, 0, 0, 0, 0, 0, 0, 0));
    }
    v.push(TpcInput::new(5, 0, 1, 0, 0, 0, 0, 0, 0));
    v.push(TpcInput::new(5, 0, 2, 0, 0, 0, 0, 0, 0));
    v
}

pub const TPC_SLOT_CLASSES: [u32; 6] = [0, 1, 2, 3, 9, 15];
pub const TPC_CAPS: [u32; 8] = [0, 0x3F, 0x11, 0x08, 0xC1, 0x04, 0xFF, 0x1F];

fn tpc_slots(g: &mut Source) -> (u32, u32) {
    let s: Vec<u32> = (0..8).map(|_| *g.pick(&TPC_SLOT_CLASSES)).collect();
    (s[0] | s[1] << 4 | s[2] << 8 | s[3] << 12, s[4] | s[5] << 4 | s[6] << 8 | s[7] << 12)
}

fn tpc_input(g: &mut Source) -> TpcInput {
    match g.int(0u32..6) {
        0 => match g.int(0u32..4) {
            0 => TpcInput::new(0, 0, g.int(0u32..2), *g.pick(&TPC_CAPS), g.int(0u32..3), g.int(0u32..10), 0, 0, 0),
            1 => {
                let (lo, hi) = tpc_slots(g);
                TpcInput::new(0, 1, g.int(0u32..2), lo, hi, 0, 0, 0, 0)
            }
            2 => TpcInput::new(0, 2, g.int(0u32..2), g.int(0u32..80), g.int(0u32..40), g.int(0u32..20), g.int(0u32..50), g.int(0u32..30), 0),
            _ => TpcInput::new(0, 3, g.int(0u32..6), 0, 0, 0, 0, 0, 0),
        },
        1 => {
            let (lo, hi) = tpc_slots(g);
            TpcInput::new(1, g.int(0u32..2), *g.pick(&TPC_CAPS), lo, hi, g.int(0u32..4), g.int(0u32..1000), g.int(0u32..1000), g.int(0u32..256) | g.int(0u32..256) << 8)
        }
        2 => TpcInput::new(2, g.int(0u32..7), g.int(0u32..4), g.int(0u32..256), g.int(0u32..256), g.int(0u32..256), g.int(0u32..256), g.int(0u32..256), g.int(0u32..10000) | g.int(0u32..5) << 16),
        3 => TpcInput::new(3, g.int(0u32..8), g.int(0u32..65536), g.int(0u32..6000), g.int(0u32..100000), 0, 0, 0, 0),
        4 => TpcInput::new(4, g.int(0u32..21), g.int(0u32..256), 0, 0, 0, 0, 0, 0),
        _ => TpcInput::new(5, g.int(0u32..5), g.int(0u32..3), 0, 0, 0, 0, 0, 0),
    }
}

fn gen_tpc(g: &mut Source) -> TpcCase {
    let mut inputs: Vec<TpcInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = tpc_witness_inputs(),
        1 => {
            for sc in 0..=4u32 {
                inputs.push(TpcInput::new(5, sc, 0, 0, 0, 0, 0, 0, 0));
            }
        }
        2 => {
            let n = g.int(2usize..=TPC_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(tpc_input(g));
            }
        }
        3 => {
            inputs = vec![tpc_input(g), tpc_input(g)];
        }
        _ => {
            let n = g.int(1usize..=TPC_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(tpc_input(g));
            }
        }
    }
    inputs.truncate(TPC_MAX_INPUTS);
    TpcCase { inputs }
}

fn shrink_tpc(c: &TpcCase, visitor: &mut dyn FnMut(TpcCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: TpcCase, visitor: &mut dyn FnMut(TpcCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(TpcCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                _ => c.inputs[i].p3,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                _ => cand.inputs[i].p3 = 0,
            }
            if !cand.in_support() {
                continue;
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_tpc(c: &TpcCase, g: &mut Source) -> TpcCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = tpc_input(g);
    } else if m.inputs.len() < TPC_MAX_INPUTS {
        m.inputs.push(tpc_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the top_coproc_panel slice, shrinker/mutator attached.
pub fn tpc_gen() -> impl ephyra::Gen<Value = TpcCase> {
    gen_tpc.with_shrink(shrink_tpc).with_mutate(mutate_tpc).boxed()
}

// ---- wozix_ssh_bridge slice (A2-1476, ROCK-88) ----

/// Upper bound on inputs per `WsbCase` (witness bundle needs 61).
pub const WSB_MAX_INPUTS: usize = 64;

/// IP literals by index for kind 1 (shared driver/model table).
pub const WSB_IPS: [&str; 16] = [
    "127.0.0.1", "10.42.0.2", "172.16.0.5", "172.31.255.255",
    "172.32.0.1", "203.0.113.1", "169.254.1.1", "8.8.8.8",
    "1.1.1.1", "11.0.0.1", "172.15.0.1", "192.167.1.1",
    "::1", "fe80::1", "fd00::1", "2606:4700:4700::1111",
];

/// Byte payloads by index for kind 6 (hex; shared driver/model table).
pub const WSB_PAYLOADS: [&str; 8] = [
    "61ff6662",       // a IAC WILL b (strip drops 3)
    "61ffff62",       // a IAC IAC b (escaped 255)
    "61fff06162",     // a IAC SB .. unterminated
    "61fff06162fff062", // a IAC SB b IAC SE c
    "610a62",         // a LF b (translate -> CR)
    "610d0a62",       // a CR LF b (unchanged)
    "0a0a",           // LF LF
    "ff",             // lone IAC at end
];

/// One wozix_ssh_bridge scenario:
///   kind 0 (auth gate): `p0` = mode (0 env unset, 1 file missing,
///   2 password-only, 3 publickey+keyid, 4 bare `publickey`, 5 mixed);
///   kind 1 (target guard): `p0` = index into `WSB_IPS`;
///   kind 2 (NAWS): `p0` = cols, `p1` = rows (clamped to 0..=0xFFFF);
///   kind 3 (session slot): `p0` = limit, `p1` = live-slot bitmask,
///   `p2` = dead-slot bitmask (bits >= limit ignored);
///   kind 4 (bridge() gates): `p0` = scenario (0 public target,
///   1 auth env unset, 2 auth password file, 3 auth ok + dead port,
///   4 cap full, 5 allow-public + dead port);
///   kind 5 (JSON log): `p0` = event index (0 session_start,
///   1 error, 2 naws, 3 session_end);
///   kind 6 (byte transforms): `p0` = 0 strip_iac / 1 translate_lf,
///   `p1` = index into `WSB_PAYLOADS`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WsbInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl WsbInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> WsbInput {
        WsbInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WsbCase {
    pub inputs: Vec<WsbInput>,
}

impl WsbCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= WSB_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 5 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                1 => i.p0 <= 15 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                2 => i.p0 <= 70000 && i.p1 <= 70000 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                3 => i.p0 <= 4 && i.p1 <= 15 && i.p2 <= 15 && i.p1 & i.p2 == 0
                    && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                4 => i.p0 <= 5 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                5 => i.p0 <= 3 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                6 => i.p0 <= 1 && i.p1 <= 7 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64
            + self.inputs.iter().map(|i| {
                (i.kind as u64) + i.p0 as u64 + i.p1 as u64 + i.p2 as u64 + i.p3 as u64
                    + i.p4 as u64 + i.p5 as u64 + i.p6 as u64 + i.p7 as u64
            }).sum::<u64>()
    }
}

/// One tripwire per `wozix_ssh_bridge::WSB_MUTATIONS` family.
pub fn wsb_witness_inputs() -> Vec<WsbInput> {
    let mut v: Vec<WsbInput> = Vec::new();
    for m in 0..=5u32 {
        v.push(WsbInput::new(0, m, 0, 0, 0, 0, 0, 0, 0));
    }
    for idx in 0..=15u32 {
        v.push(WsbInput::new(1, idx, 0, 0, 0, 0, 0, 0, 0));
    }
    for (c, r) in [(80u32, 24u32), (0, 0), (65535, 65535), (70000, 1), (1, 70000), (256, 512)] {
        v.push(WsbInput::new(2, c, r, 0, 0, 0, 0, 0, 0));
    }
    // Slots: empty, live head, dead head reclaim, full live, mixed, off.
    for (lim, live, dead) in [
        (2u32, 0u32, 0u32), (2, 1, 0), (2, 0, 1), (2, 3, 0),
        (4, 0b0101, 0b0010), (0, 0, 0), (4, 0b1110, 0b0001),
    ] {
        v.push(WsbInput::new(3, lim, live, dead, 0, 0, 0, 0, 0));
    }
    for sc in 0..=5u32 {
        v.push(WsbInput::new(4, sc, 0, 0, 0, 0, 0, 0, 0));
    }
    for ev in 0..=3u32 {
        v.push(WsbInput::new(5, ev, 0, 0, 0, 0, 0, 0, 0));
    }
    for t in 0..=1u32 {
        for idx in 0..=7u32 {
            v.push(WsbInput::new(6, t, idx, 0, 0, 0, 0, 0, 0));
        }
    }
    v
}

fn wsb_input(g: &mut Source) -> WsbInput {
    match g.int(0u32..7) {
        0 => WsbInput::new(0, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
        1 => WsbInput::new(1, g.int(0u32..16), 0, 0, 0, 0, 0, 0, 0),
        2 => WsbInput::new(2, g.int(0u32..70001), g.int(0u32..70001), 0, 0, 0, 0, 0, 0),
        3 => {
            let live = g.int(0u32..16);
            let dead = g.int(0u32..16) & !live;
            WsbInput::new(3, g.int(0u32..5), live, dead, 0, 0, 0, 0, 0)
        }
        4 => WsbInput::new(4, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
        5 => WsbInput::new(5, g.int(0u32..4), 0, 0, 0, 0, 0, 0, 0),
        _ => WsbInput::new(6, g.int(0u32..2), g.int(0u32..8), 0, 0, 0, 0, 0, 0),
    }
}

fn gen_wsb(g: &mut Source) -> WsbCase {
    let mut inputs: Vec<WsbInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = wsb_witness_inputs(),
        1 => {
            for sc in 0..=5u32 {
                inputs.push(WsbInput::new(4, sc, 0, 0, 0, 0, 0, 0, 0));
            }
        }
        2 => {
            let n = g.int(2usize..=WSB_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(wsb_input(g));
            }
        }
        3 => {
            inputs = vec![wsb_input(g), wsb_input(g)];
        }
        _ => {
            let n = g.int(1usize..=WSB_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(wsb_input(g));
            }
        }
    }
    inputs.truncate(WSB_MAX_INPUTS);
    WsbCase { inputs }
}

fn shrink_wsb(c: &WsbCase, visitor: &mut dyn FnMut(WsbCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: WsbCase, visitor: &mut dyn FnMut(WsbCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(WsbCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                _ => c.inputs[i].p3,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                _ => cand.inputs[i].p3 = 0,
            }
            if !cand.in_support() {
                continue;
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_wsb(c: &WsbCase, g: &mut Source) -> WsbCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = wsb_input(g);
    } else if m.inputs.len() < WSB_MAX_INPUTS {
        m.inputs.push(wsb_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the wozix_ssh_bridge slice, shrinker/mutator attached.
pub fn wsb_gen() -> impl ephyra::Gen<Value = WsbCase> {
    gen_wsb.with_shrink(shrink_wsb).with_mutate(mutate_wsb).boxed()
}

// ---- crtblank_screensaver slice (A2-1479, ROCK-89) ----

/// Upper bound on inputs per `CrtCase` (witness bundle needs ~52).
pub const CRT_MAX_INPUTS: usize = 64;

/// `cb_parse_seconds` strings by index (shared driver/model table).
pub const CRT_SECS: [&str; 16] = [
    "", "0", "1", "007", "59", "300", "86400", "86401",
    "99999", "9999999999999999999999", "12a", " 12", "12 ", "-5", "8640", "00086400",
];

/// argv tokens by code (shared driver/model table).
pub const CRT_TOKENS: [&str; 16] = [
    "-h", "--help", "-n", "-m", "--mousetext", "-c", "--clock", "-t",
    "--timeout", "--timeout=60", "--timeout=0", "--timeout=86400", "--timeout=abc", "bogus", "59", "--timeout=",
];

/// argv scenarios by index, as token codes (shared driver/model table).
pub const CRT_ARGV: [&[u32]; 16] = [
    &[], &[0], &[1], &[2], &[3, 5], &[4, 6], &[7, 14], &[8, 14],
    &[7], &[9], &[10], &[11, 2, 3], &[13], &[7, 12], &[15], &[5, 7, 11],
];

/// One crtblank_screensaver scenario:
///   kind 0 (parse_seconds): `p0` = index into `CRT_SECS`;
///   kind 1 (cb_parse): `p0` = index into `CRT_ARGV`;
///   kind 2 (mover): `p0` = width, `p1` = cols, `p2` = rows,
///   `p3` = steps;
///   kind 3 (sequences): `p0` = 0 clear / 1 glyph / 2 move(`p1`=row,
///   `p2`=col) / 3 clock(`p1`=secs), `p3` = buffer size;
///   kind 4 (idle deadline): `p0` = now ticks, `p1` = timeout seconds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CrtInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl CrtInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> CrtInput {
        CrtInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CrtCase {
    pub inputs: Vec<CrtInput>,
}

impl CrtCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= CRT_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 15 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                1 => i.p0 <= 15 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                2 => i.p0 <= 255 && i.p1 <= 255 && i.p2 <= 255 && i.p3 <= 2000
                    && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                3 => i.p0 <= 3 && i.p3 <= 24 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0
                    && (i.p0 != 2 || (i.p1 <= 2000 && i.p2 <= 2000)),
                4 => i.p1 <= 86400 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64
            + self.inputs.iter().map(|i| {
                (i.kind as u64) + i.p0 as u64 + i.p1 as u64 + i.p2 as u64 + i.p3 as u64
                    + i.p4 as u64 + i.p5 as u64 + i.p6 as u64 + i.p7 as u64
            }).sum::<u64>()
    }
}

/// One tripwire per `crtblank_screensaver::CRT_MUTATIONS` family.
pub fn crt_witness_inputs() -> Vec<CrtInput> {
    let mut v: Vec<CrtInput> = Vec::new();
    for idx in 0..=15u32 {
        v.push(CrtInput::new(0, idx, 0, 0, 0, 0, 0, 0, 0));
    }
    for idx in 0..=15u32 {
        v.push(CrtInput::new(1, idx, 0, 0, 0, 0, 0, 0, 0));
    }
    for (w, c, r, s) in [
        (2u32, 80u32, 24u32, 0u32), (2, 80, 24, 79), (2, 80, 24, 81),
        (8, 80, 24, 500), (5, 40, 24, 200), (8, 40, 24, 1000),
        (0, 80, 24, 10), (100, 80, 24, 10), (2, 3, 2, 20), (1, 1, 1, 5),
        (2, 80, 24, 1920),
    ] {
        v.push(CrtInput::new(2, w, c, r, s, 0, 0, 0, 0));
    }
    for (k, a, b, n) in [
        (0u32, 0u32, 0u32, 24u32), (0, 0, 0, 7), (0, 0, 0, 8),
        (1, 0, 0, 24), (1, 0, 0, 2),
        (2, 1, 1, 24), (2, 24, 80, 24), (2, 0, 0, 24), (2, 1000, 1000, 24),
        (3, 0, 0, 24), (3, 3661, 0, 24), (3, 86399, 0, 24), (3, 86400, 0, 24),
        (3, 45296, 0, 5), (3, 45296, 0, 6),
    ] {
        v.push(CrtInput::new(3, k, a, b, n, 0, 0, 0, 0));
    }
    for (now, t) in [(0u32, 300u32), (1000, 300), (1000, 1), (60, 86400)] {
        v.push(CrtInput::new(4, now, t, 0, 0, 0, 0, 0, 0));
    }
    v
}

fn crt_input(g: &mut Source) -> CrtInput {
    match g.int(0u32..5) {
        0 => CrtInput::new(0, g.int(0u32..16), 0, 0, 0, 0, 0, 0, 0),
        1 => CrtInput::new(1, g.int(0u32..16), 0, 0, 0, 0, 0, 0, 0),
        2 => {
            let cols = [1u32, 3, 40, 80, 240][g.int(0u32..5) as usize];
            let rows = [1u32, 2, 24][g.int(0u32..3) as usize];
            CrtInput::new(2, g.int(0u32..90), cols, rows, g.int(0u32..2001), 0, 0, 0, 0)
        }
        3 => CrtInput::new(
            3, g.int(0u32..4), g.int(0u32..2001), g.int(0u32..2001), g.int(0u32..25), 0, 0, 0, 0,
        ),
        _ => CrtInput::new(4, g.int(0u32..100000), g.int(0u32..86401), 0, 0, 0, 0, 0, 0),
    }
}

fn gen_crt(g: &mut Source) -> CrtCase {
    let mut inputs: Vec<CrtInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = crt_witness_inputs(),
        1 => {
            for idx in 0..=15u32 {
                inputs.push(CrtInput::new(1, idx, 0, 0, 0, 0, 0, 0, 0));
            }
        }
        2 => {
            let n = g.int(2usize..=CRT_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(crt_input(g));
            }
        }
        3 => {
            inputs = vec![crt_input(g), crt_input(g)];
        }
        _ => {
            let n = g.int(1usize..=CRT_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(crt_input(g));
            }
        }
    }
    inputs.truncate(CRT_MAX_INPUTS);
    CrtCase { inputs }
}

fn shrink_crt(c: &CrtCase, visitor: &mut dyn FnMut(CrtCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: CrtCase, visitor: &mut dyn FnMut(CrtCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(CrtCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                _ => c.inputs[i].p3,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                _ => cand.inputs[i].p3 = 0,
            }
            if !cand.in_support() {
                continue;
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_crt(c: &CrtCase, g: &mut Source) -> CrtCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = crt_input(g);
    } else if m.inputs.len() < CRT_MAX_INPUTS {
        m.inputs.push(crt_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the crtblank_screensaver slice, shrinker/mutator attached.
pub fn crt_gen() -> impl ephyra::Gen<Value = CrtCase> {
    gen_crt.with_shrink(shrink_crt).with_mutate(mutate_crt).boxed()
}

// ---- lsslot_cleanroom_sigs slice (A2-1483, ROCK-90) ----

/// Upper bound on inputs per `LscCase` (witness bundle needs 73).

/// One lsslot_cleanroom_sigs scenario:
///   kind 0 (classify): `p0..p5` = $Cn01/$Cn03/$Cn05/$Cn07/$Cn0B/$Cn0C;
///   kind 1 (softSP tag): `p0` = page pattern index (see driver table);
///   kind 2 (CoGS samples): `p0` = variant index (see driver table);
///   kind 3 (label precedence): `p0` = internal, `p1` = ROM class id,
///   `p2` = softsp, `p3` = cogs, `p4` = w5100, `p5` = via,
///   `p6` = a2pico2;
///   kind 4 (top slot name): `p0` = kernel slot class;
///   kind 5 (NSC registers): `p0` = variant index (see driver table);
///   kind 6 (CRC/A2Pico2 page): `p0` = page pattern index;
///   kind 7 (probe gates): `p0` = internal, `p1` = ROM class id,
///   `p2` = softsp, `p3` = cogs result, `p4` = w5100 result.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct LscInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl LscInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> LscInput {
        LscInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct LscCase {
    pub inputs: Vec<LscInput>,
}

impl LscCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= LSC_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => [i.p0, i.p1, i.p2, i.p3, i.p4, i.p5].iter().all(|v| *v <= 255)
                    && i.p6 == 0 && i.p7 == 0,
                1 => i.p0 <= 7 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                2 => i.p0 <= 8 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                3 => i.p0 <= 1 && i.p1 <= 12 && [i.p2, i.p3, i.p4, i.p5, i.p6].iter().all(|v| *v <= 1) && i.p7 == 0,
                4 => i.p0 <= 5 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                5 => i.p0 <= 9 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                6 => i.p0 <= 4 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                7 => i.p0 <= 1 && i.p1 <= 12 && [i.p2, i.p3, i.p4].iter().all(|v| *v <= 1)
                    && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64
            + self.inputs.iter().map(|i| {
                (i.kind as u64) + i.p0 as u64 + i.p1 as u64 + i.p2 as u64 + i.p3 as u64
                    + i.p4 as u64 + i.p5 as u64 + i.p6 as u64 + i.p7 as u64
            }).sum::<u64>()
    }
}

pub const LSC_MAX_INPUTS: usize = 80;

/// One tripwire per `lsslot_cleanroom_sigs::LSC_MUTATIONS` family.
pub fn lsc_witness_inputs() -> Vec<LscInput> {
    let mut v: Vec<LscInput> = Vec::new();
    // Classify: SSC/mouse/printer/pascal generic, SmartPort $00/$03,
    // Disk II, ProDOS block other-$Cn07, one-byte-off negatives, empty.
    for (a, b, c, d, e, f) in [
        (0u32, 0u32, 0x38u32, 0x18u32, 0x01u32, 0x31u32),
        (0, 0, 0x38, 0x18, 0x01, 0x20),
        (0, 0, 0x38, 0x18, 0x01, 0x10),
        (0, 0, 0x38, 0x18, 0x01, 0x11),
        (0, 0, 0x38, 0x18, 0x01, 0x99),
        (0x20, 0x00, 0x03, 0x00, 0, 0),
        (0x20, 0x00, 0x03, 0x03, 0, 0),
        (0x20, 0x00, 0x03, 0x3C, 0, 0),
        (0x20, 0x00, 0x03, 0x42, 0, 0),
        (0x20, 0x01, 0x03, 0x00, 0, 0),
        (0x21, 0x00, 0x03, 0x00, 0, 0),
        (0, 0, 0x38, 0x18, 0x02, 0x31),
        (0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF),
        (0, 0, 0, 0, 0, 0),
        (0x20, 0x00, 0x04, 0x00, 0, 0),
        (0, 0, 0x38, 0x19, 0x01, 0x31),
    ] {
        v.push(LscInput::new(0, a, b, c, d, e, f, 0, 0));
    }
    for pat in 0..=7u32 {
        v.push(LscInput::new(1, pat, 0, 0, 0, 0, 0, 0, 0));
    }
    for var in 0..=8u32 {
        v.push(LscInput::new(2, var, 0, 0, 0, 0, 0, 0, 0));
    }
    // Label precedence corners.
    for (i, t, ss, cg, w5, via, p2) in [
        (0u32, 1u32, 0u32, 0u32, 0u32, 0u32, 0u32),
        (0, 1, 1, 0, 0, 0, 0),
        (0, 1, 0, 0, 0, 0, 1),
        (0, 0, 0, 1, 1, 1, 0),
        (0, 0, 0, 0, 1, 0, 0),
        (0, 0, 0, 0, 0, 1, 0),
        (0, 4, 0, 0, 0, 0, 0),
        (0, 9, 0, 0, 0, 0, 0),
        (1, 0, 0, 1, 1, 0, 0),
        (1, 0, 0, 0, 0, 0, 0),
        (1, 2, 0, 0, 0, 0, 0),
    ] {
        v.push(LscInput::new(3, i, t, ss, cg, w5, via, p2, 0));
    }
    for cls in 0..=5u32 {
        v.push(LscInput::new(4, cls, 0, 0, 0, 0, 0, 0, 0));
    }
    for var in 0..=9u32 {
        v.push(LscInput::new(5, var, 0, 0, 0, 0, 0, 0, 0));
    }
    for pat in 0..=4u32 {
        v.push(LscInput::new(6, pat, 0, 0, 0, 0, 0, 0, 0));
    }
    for (i, t, ss, cg, w5) in [
        (0u32, 0u32, 0u32, 0u32, 0u32), (0, 0, 0, 0, 1), (1, 1, 0, 0, 0),
        (0, 1, 0, 0, 0), (0, 1, 1, 0, 0), (0, 1, 0, 1, 0), (0, 2, 0, 0, 0),
        (1, 0, 0, 1, 1),
    ] {
        v.push(LscInput::new(7, i, t, ss, cg, w5, 0, 0, 0));
    }
    v
}

fn lsc_input(g: &mut Source) -> LscInput {
    match g.int(0u32..8) {
        0 => {
            let mut b = |opts: &[u32]| opts[g.int(0u32..opts.len() as u32) as usize];
            LscInput::new(
                0,
                b(&[0, 0x20, 0x21, 0xFF]), b(&[0, 0, 1, 0xFF]),
                b(&[0x38, 0x03, 0x04, 0]), b(&[0x18, 0x00, 0x03, 0x3C, 0x42]),
                b(&[0x01, 0x02, 0]), b(&[0x31, 0x20, 0x11, 0x99, 0]),
                0, 0,
            )
        }
        1 => LscInput::new(1, g.int(0u32..8), 0, 0, 0, 0, 0, 0, 0),
        2 => LscInput::new(2, g.int(0u32..10), 0, 0, 0, 0, 0, 0, 0),
        3 => LscInput::new(
            3, g.int(0u32..2), g.int(0u32..13), g.int(0u32..2), g.int(0u32..2),
            g.int(0u32..2), g.int(0u32..2), g.int(0u32..2), 0,
        ),
        4 => LscInput::new(4, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
        5 => LscInput::new(5, g.int(0u32..10), 0, 0, 0, 0, 0, 0, 0),
        6 => LscInput::new(6, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        _ => LscInput::new(
            7, g.int(0u32..2), g.int(0u32..13), g.int(0u32..2), g.int(0u32..2),
            g.int(0u32..2), 0, 0, 0,
        ),
    }
}

fn gen_lsc(g: &mut Source) -> LscCase {
    let mut inputs: Vec<LscInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = lsc_witness_inputs(),
        1 => {
            for pat in 0..=7u32 {
                inputs.push(LscInput::new(1, pat, 0, 0, 0, 0, 0, 0, 0));
            }
            for var in 0..=9u32 {
                inputs.push(LscInput::new(5, var, 0, 0, 0, 0, 0, 0, 0));
            }
        }
        2 => {
            let n = g.int(2usize..=LSC_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(lsc_input(g));
            }
        }
        3 => {
            inputs = vec![lsc_input(g), lsc_input(g)];
        }
        _ => {
            let n = g.int(1usize..=LSC_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(lsc_input(g));
            }
        }
    }
    inputs.truncate(LSC_MAX_INPUTS);
    LscCase { inputs }
}

fn shrink_lsc(c: &LscCase, visitor: &mut dyn FnMut(LscCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: LscCase, visitor: &mut dyn FnMut(LscCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(LscCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                _ => c.inputs[i].p3,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                _ => cand.inputs[i].p3 = 0,
            }
            if !cand.in_support() {
                continue;
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_lsc(c: &LscCase, g: &mut Source) -> LscCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = lsc_input(g);
    } else if m.inputs.len() < LSC_MAX_INPUTS {
        m.inputs.push(lsc_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the lsslot_cleanroom_sigs slice, shrinker/mutator attached.
pub fn lsc_gen() -> impl ephyra::Gen<Value = LscCase> {
    gen_lsc.with_shrink(shrink_lsc).with_mutate(mutate_lsc).boxed()
}

// ---- crtblank_color_gate slice (A2-1487, ROCK-91) ----

/// Upper bound on inputs per `CbgCase` (witness bundle needs ~48).
pub const CBG_MAX_INPUTS: usize = 64;

/// TERM strings by index; index 16 is NULL.
pub const CBG_TERMS: [&str; 16] = [
    "", "xterm", "xterm-256color", "vt100", "vt220", "ansi", "screen", "tmux-3a",
    "linux", "dumb", "unknown-xyz", "st-25", "rxvt-unicode", "alacritty", "kitty", "cygwin",
];
/// --color values by index; index 0 is NULL.
pub const CBG_PARSE_VALUES: [&str; 11] = [
    "", "", "auto", "always", "yes", "force", "never", "no", "none", "bogus", "ALWAYS",
];
/// Saver-loop scripts by index: (advance_ticks, kind) kind 0 tick,
/// 1 key, 2 signal. Shared driver/model table.
pub const CBG_SCRIPTS: &[&[(u32, u32)]] = &[
    &[(10, 0), (10, 0), (80, 0)],
    &[(30, 1)],
    &[(0, 0), (130, 0), (10, 1)],
    &[(50, 0), (5, 1)],
    &[(70, 0), (20, 1)],
    &[(10, 2)],
    &[(0, 0), (119, 0), (1, 0), (5, 1)],
    &[(200, 0)],
    &[(61, 0), (0, 2)],
    &[(130, 0), (130, 0), (130, 0), (130, 0)],
];

/// One crtblank_color_gate scenario:
///   kind 0 (saver loop): `p0` = flags (glyph=1, clock=2),
///   `p1` = immediate, `p2` = cols, `p3` = rows, `p4` = timeout secs,
///   `p5` = script index into `CBG_SCRIPTS`;
///   kind 1 (gate resolve): `p0` = mode, `p1` = tty, `p2` = TERM index
///   (16 = NULL), `p3` = NO_COLOR;
///   kind 2 (gate parse): `p0` = value index into `CBG_PARSE_VALUES`;
///   kind 3 (sequences): like ROCK-89 kind 3 (`p0` kind, `p1`/`p2`
///   args, `p3` buffer size).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CbgInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl CbgInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> CbgInput {
        CbgInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CbgCase {
    pub inputs: Vec<CbgInput>,
}

impl CbgCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= CBG_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 3 && i.p1 <= 1 && i.p2 >= 1 && i.p2 <= 255 && i.p3 >= 1 && i.p3 <= 255
                    && (1..=86400).contains(&i.p4) && i.p5 <= 9 && i.p6 == 0 && i.p7 == 0,
                1 => i.p0 <= 2 && i.p1 <= 1 && i.p2 <= 16 && i.p3 <= 1
                    && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                2 => i.p0 <= 10 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                3 => i.p0 <= 3 && i.p3 <= 24 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0
                    && (i.p0 != 2 || (i.p1 <= 2000 && i.p2 <= 2000)),
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64
            + self.inputs.iter().map(|i| {
                (i.kind as u64) + i.p0 as u64 + i.p1 as u64 + i.p2 as u64 + i.p3 as u64
                    + i.p4 as u64 + i.p5 as u64 + i.p6 as u64 + i.p7 as u64
            }).sum::<u64>()
    }
}

/// One tripwire per `crtblank_color_gate::CBG_MUTATIONS` family.
pub fn cbg_witness_inputs() -> Vec<CbgInput> {
    let mut v: Vec<CbgInput> = Vec::new();
    // Saver loop: idle key, idle timeout into saver, immediate glyph+clock
    // frames, clear-only saver, clear saver after idle, idle signal,
    // clock frame cadence, late frame catch-up, saver signal.
    for (f, im, c, r, t, s) in [
        (0u32, 0u32, 80u32, 24u32, 1u32, 0u32), (0, 0, 80, 24, 1, 1),
        (3, 1, 80, 24, 300, 2), (0, 1, 40, 24, 300, 3), (0, 0, 80, 24, 1, 4),
        (0, 0, 80, 24, 1, 5), (2, 1, 80, 24, 300, 6), (1, 1, 40, 24, 300, 7),
        (1, 0, 80, 24, 1, 8), (3, 0, 80, 24, 2, 2), (1, 1, 3, 24, 300, 9),
    ] {
        v.push(CbgInput::new(0, f, im, c, r, t, s, 0, 0));
    }
    for (m, tty, term, nc) in [
        (0u32, 1u32, 1u32, 0u32), (0, 1, 1, 1), (0, 0, 1, 0), (0, 1, 9, 0),
        (0, 1, 0, 0), (0, 1, 16, 0), (0, 1, 3, 0), (1, 0, 9, 1),
        (2, 1, 1, 0), (0, 1, 10, 0),
    ] {
        v.push(CbgInput::new(1, m, tty, term, nc, 0, 0, 0, 0));
    }
    for idx in 0..=10u32 {
        v.push(CbgInput::new(2, idx, 0, 0, 0, 0, 0, 0, 0));
    }
    for (k, a, b, n) in [
        (0u32, 0u32, 0u32, 24u32), (0, 0, 0, 7),
        (1, 0, 0, 24), (1, 0, 0, 2),
        (2, 1, 1, 24), (2, 1000, 1000, 24),
        (3, 3661, 0, 24), (3, 86399, 0, 24), (3, 45296, 0, 5),
    ] {
        v.push(CbgInput::new(3, k, a, b, n, 0, 0, 0, 0));
    }
    v
}

fn cbg_input(g: &mut Source) -> CbgInput {
    match g.int(0u32..4) {
        0 => CbgInput::new(
            0, g.int(0u32..4), g.int(0u32..2),
            [80u32, 40, 3, 240][g.int(0u32..4) as usize],
            [24u32, 24, 2, 1][g.int(0u32..4) as usize],
            [1u32, 2, 300][g.int(0u32..3) as usize],
            g.int(0u32..10), 0, 0,
        ),
        1 => CbgInput::new(1, g.int(0u32..3), g.int(0u32..2), g.int(0u32..17), g.int(0u32..2), 0, 0, 0, 0),
        2 => CbgInput::new(2, g.int(0u32..11), 0, 0, 0, 0, 0, 0, 0),
        _ => CbgInput::new(3, g.int(0u32..4), g.int(0u32..2001), g.int(0u32..2001), g.int(0u32..25), 0, 0, 0, 0),
    }
}

fn gen_cbg(g: &mut Source) -> CbgCase {
    let mut inputs: Vec<CbgInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = cbg_witness_inputs(),
        1 => {
            for idx in 0..=10u32 {
                inputs.push(CbgInput::new(2, idx, 0, 0, 0, 0, 0, 0, 0));
            }
        }
        2 => {
            let n = g.int(2usize..=CBG_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(cbg_input(g));
            }
        }
        3 => {
            inputs = vec![cbg_input(g), cbg_input(g)];
        }
        _ => {
            let n = g.int(1usize..=CBG_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(cbg_input(g));
            }
        }
    }
    inputs.truncate(CBG_MAX_INPUTS);
    CbgCase { inputs }
}

fn shrink_cbg(c: &CbgCase, visitor: &mut dyn FnMut(CbgCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: CbgCase, visitor: &mut dyn FnMut(CbgCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(CbgCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                _ => c.inputs[i].p3,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                _ => cand.inputs[i].p3 = 0,
            }
            if !cand.in_support() {
                continue;
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_cbg(c: &CbgCase, g: &mut Source) -> CbgCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = cbg_input(g);
    } else if m.inputs.len() < CBG_MAX_INPUTS {
        m.inputs.push(cbg_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the crtblank_color_gate slice, shrinker/mutator attached.
pub fn cbg_gen() -> impl ephyra::Gen<Value = CbgCase> {
    gen_cbg.with_shrink(shrink_cbg).with_mutate(mutate_cbg).boxed()
}

// ---- a2xterm_sgr_lc_overlay slice (A2-1491, ROCK-92) ----

/// Upper bound on inputs per `AslCase` (witness bundle needs ~52).
pub const ASL_MAX_INPUTS: usize = 64;

/// Raw CSI payloads by index for kind 1 (shared driver/model table;
/// `\e` is ESC).
pub const ASL_RAW: [&str; 10] = [
    "\\e[1;;32mA",
    "\\e[999mA",
    "\\e[;mA",
    "\\e[1;2;3;4;31;44;1;32;35mA",
    "\\e[mA",
    "\\e[38;5;196mA",
    "\\e[01mA",
    "\\e[1xA",
    "\\e[31mAB",
    "\\e[7;27mA",
];

/// Alloc-source variants by index for kind 2 (shared driver/model table).
pub const ASL_ALLOC_TEXT: [&str; 4] = [
    "",
    "p = malloc(n);\n",
    "/* malloc( is only mentioned */\n",
    "q = strdup(s); r = calloc(1, 2);\n",
];

/// One a2xterm_sgr_lc_overlay scenario:
///   kind 0 (SGR feed): `p0` = code count, `p1..p4` = codes,
///   `p5` = suffix (0 none, 1 ESC[m+B, 2 ESC[0m+B, 3 ESC[p6m+B);
///   kind 1 (malformed CSI): `p0` = index into `ASL_RAW`;
///   kind 2 (heap wrap): `p0` = heap_start, `p1` = stack,
///   `p2` = index into `ASL_ALLOC_TEXT`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AslInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl AslInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> AslInput {
        AslInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AslCase {
    pub inputs: Vec<AslInput>,
}

impl AslCase {
    pub fn in_support(&self) -> bool {
        !self.inputs.is_empty()
            && self.inputs.len() <= ASL_MAX_INPUTS
            && self.inputs.iter().all(|i| match i.kind {
                0 => i.p0 <= 4 && i.p5 <= 3
                    && [i.p1, i.p2, i.p3, i.p4, i.p6].iter().all(|v| *v <= 255) && i.p7 == 0,
                1 => i.p0 <= 9 && i.p1 == 0 && i.p2 == 0 && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                2 => i.p0 <= 0xFFFF && i.p1 <= 0xFFFF && i.p2 <= 3
                    && i.p3 == 0 && i.p4 == 0 && i.p5 == 0 && i.p6 == 0 && i.p7 == 0,
                _ => false,
            })
    }
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64
            + self.inputs.iter().map(|i| {
                (i.kind as u64) + i.p0 as u64 + i.p1 as u64 + i.p2 as u64 + i.p3 as u64
                    + i.p4 as u64 + i.p5 as u64 + i.p6 as u64 + i.p7 as u64
            }).sum::<u64>()
    }
}

/// One tripwire per `a2xterm_sgr_lc_overlay::ASL_MUTATIONS` family.
pub fn asl_witness_inputs() -> Vec<AslInput> {
    let mut v: Vec<AslInput> = Vec::new();
    for (n, codes, suf, extra) in [
        (0u32, [0u32, 0, 0, 0], 0u32, 0u32),
        (1, [32, 0, 0, 0], 0, 0),
        (1, [47, 0, 0, 0], 0, 0),
        (1, [1, 0, 0, 0], 0, 0),
        (1, [7, 0, 0, 0], 0, 0),
        (3, [1, 32, 44, 0], 0, 0),
        (3, [1, 32, 22, 0], 0, 0),
        (2, [35, 46, 39, 0], 0, 0),
        (2, [35, 46, 41, 49], 0, 0),
        (2, [38, 99, 0, 0], 0, 0),
        (1, [37, 0, 0, 0], 1, 0),
        (1, [31, 0, 0, 0], 2, 0),
        (2, [1, 31, 0, 0], 3, 27),
        (2, [1, 31, 0, 0], 3, 7),
        (1, [30, 0, 0, 0], 3, 49),
        (1, [40, 0, 0, 0], 3, 39),
    ] {
        v.push(AslInput::new(0, n, codes[0], codes[1], codes[2], codes[3], suf, extra, 0));
    }
    for idx in 0..=9u32 {
        v.push(AslInput::new(1, idx, 0, 0, 0, 0, 0, 0, 0));
    }
    // Heap wrap: clean room, exact boundary, wrapped inert, wrapped
    // allocating, comment-only alloc mention.
    for (hs, st, at) in [
        (0xB171u32, 0xBF00u32, 0u32), (0xB700, 0xBF00, 0), (0xBC8C, 0xBF00, 0),
        (0xBC8C, 0xBF00, 1), (0xBC8C, 0xBF00, 2), (0xBC8C, 0xBF00, 3),
        (0xB800, 0xBF00, 3), (0x0000, 0xBF00, 1),
    ] {
        v.push(AslInput::new(2, hs, st, at, 0, 0, 0, 0, 0));
    }
    v
}

pub const ASL_SGR_CODES: [u32; 18] = [0, 1, 7, 22, 27, 30, 31, 32, 37, 39, 40, 41, 47, 49, 90, 38, 5, 99];

fn asl_input(g: &mut Source) -> AslInput {
    match g.int(0u32..3) {
        0 => {
            let n = g.int(0u32..5);
            let suf = g.int(0u32..4);
            let c1 = *g.pick(&ASL_SGR_CODES);
            let c2 = *g.pick(&ASL_SGR_CODES);
            let c3 = *g.pick(&ASL_SGR_CODES);
            let c4 = *g.pick(&ASL_SGR_CODES);
            let c5 = *g.pick(&ASL_SGR_CODES);
            AslInput::new(0, n, c1, c2, c3, c4, suf, c5, 0)
        }
        1 => AslInput::new(1, g.int(0u32..10), 0, 0, 0, 0, 0, 0, 0),
        _ => AslInput::new(
            2, g.int(0u32..0x10000), g.int(0u32..0x10000), g.int(0u32..4), 0, 0, 0, 0, 0,
        ),
    }
}

fn gen_asl(g: &mut Source) -> AslCase {
    let mut inputs: Vec<AslInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = asl_witness_inputs(),
        1 => {
            for idx in 0..=9u32 {
                inputs.push(AslInput::new(1, idx, 0, 0, 0, 0, 0, 0, 0));
            }
        }
        2 => {
            let n = g.int(2usize..=ASL_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(asl_input(g));
            }
        }
        3 => {
            inputs = vec![asl_input(g), asl_input(g)];
        }
        _ => {
            let n = g.int(1usize..=ASL_MAX_INPUTS);
            for _ in 0..n {
                inputs.push(asl_input(g));
            }
        }
    }
    inputs.truncate(ASL_MAX_INPUTS);
    AslCase { inputs }
}

fn shrink_asl(c: &AslCase, visitor: &mut dyn FnMut(AslCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let try_visit = |cand: AslCase, visitor: &mut dyn FnMut(AslCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for i in 0..c.inputs.len() {
        let mut inputs = c.inputs.clone();
        inputs.remove(i);
        try_visit(AslCase { inputs }, visitor)?;
    }
    for i in 0..c.inputs.len() {
        for field in 0..4usize {
            let old = match field {
                0 => c.inputs[i].p0,
                1 => c.inputs[i].p1,
                2 => c.inputs[i].p2,
                _ => c.inputs[i].p3,
            };
            if old == 0 {
                continue;
            }
            let mut cand = c.clone();
            match field {
                0 => cand.inputs[i].p0 = 0,
                1 => cand.inputs[i].p1 = 0,
                2 => cand.inputs[i].p2 = 0,
                _ => cand.inputs[i].p3 = 0,
            }
            if !cand.in_support() {
                continue;
            }
            try_visit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_asl(c: &AslCase, g: &mut Source) -> AslCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = asl_input(g);
    } else if m.inputs.len() < ASL_MAX_INPUTS {
        m.inputs.push(asl_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2xterm_sgr_lc_overlay slice, shrinker/mutator attached.
pub fn asl_gen() -> impl ephyra::Gen<Value = AslCase> {
    gen_asl.with_shrink(shrink_asl).with_mutate(mutate_asl).boxed()
}

// ---------------------------------------------------------------
// ROCK-93 `dead_code_trampolines` (A2-1493): synthetic Merlin/ca65
// listing scenarios for the pinned `check-dead-code.py` trampoline
// rooting and dead-routine logic.
// ---------------------------------------------------------------

/// Upper bound on inputs per `DctCase` (witness bundle needs ~14).
pub const DCT_MAX_INPUTS: usize = 16;
/// Sentinel for "no reference" in `p2`/`p6` (valid ids are 0..=8).
pub const DCT_NONE: u32 = 9;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DctInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl DctInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> DctInput {
        DctInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DctCase {
    pub inputs: Vec<DctInput>,
}

impl DctCase {
    /// The routine ids present, ascending (kind 0 inputs only).
    pub fn ids(&self) -> Vec<u8> {
        let mut v: Vec<u8> = self
            .inputs
            .iter()
            .filter(|i| i.kind == 0)
            .map(|i| i.p0 as u8)
            .collect();
        v.sort_unstable();
        v.dedup();
        v
    }

    /// The routine whose label lands in the listing's *last* file, where
    /// the pinned script's `by_addr` map can still see it (the alias pass
    /// rebinds `by_addr` per file, so only the last file survives -- see
    /// the A2-1493 capability note). `da {$ADDR}` roots count only here.
    pub fn last_file_ids(&self) -> Vec<u8> {
        let ids = self.ids();
        match ids.last() {
            None => Vec::new(),
            Some(&last) if last == 8 && ids.contains(&7) => vec![7, 8],
            Some(&last) => vec![last],
        }
    }

    fn has_id(&self, id: u8) -> bool {
        self.ids().contains(&id)
    }

    fn kind_targets(&self, kind: u8) -> Vec<u32> {
        self.inputs.iter().filter(|i| i.kind == kind).map(|i| i.p0).collect()
    }

    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > DCT_MAX_INPUTS {
            return false;
        }
        let ids = self.ids();
        if ids.len() > 9 || ids.iter().enumerate().any(|(k, id)| *id as usize != k) {
            return false;
        }
        for i in &self.inputs {
            match i.kind {
                0 => {
                    let id = i.p0 as u8;
                    if i.p0 > 8 || !self.has_id(id) {
                        return false;
                    }
                    if ids.iter().filter(|x| **x == id).count() != 1 {
                        return false;
                    }
                    if !(6..=60).contains(&i.p1) {
                        return false;
                    }
                    if i.p3 > 6 || i.p4 > 2 || i.p5 > 2 || i.p7 > 1 {
                        return false;
                    }
                    if i.p4 == 1 && id != 1 || i.p4 == 2 && id != 2 {
                        return false;
                    }
                    match i.p3 {
                        0 => {
                            if i.p2 != DCT_NONE && (i.p2 > 8 || i.p2 == i.p0 || !self.has_id(i.p2 as u8)) {
                                return false;
                            }
                        }
                        1 | 2 | 6 => {
                            if i.p2 > 8 || i.p2 == i.p0 || !self.has_id(i.p2 as u8) {
                                return false;
                            }
                        }
                        3 => {
                            if i.p2 > 8 || i.p2 == i.p0 {
                                return false;
                            }
                            if !self.last_file_ids().contains(&(i.p2 as u8)) {
                                return false;
                            }
                        }
                        _ => {
                            if i.p2 != DCT_NONE {
                                return false;
                            }
                        }
                    }
                    match i.p5 {
                        1 => {
                            if id != 7 || i.p3 != 0 || i.p2 != DCT_NONE || !self.has_id(8) {
                                return false;
                            }
                        }
                        2 => {
                            if i.p6 > 8 || i.p6 == i.p0 {
                                return false;
                            }
                        }
                        _ => {}
                    }
                    if i.p6 <= 8 && (!self.has_id(i.p6 as u8) || i.p6 == i.p0) {
                        return false;
                    }
                }
                1 => {
                    if i.p0 > 8 || !self.has_id(i.p0 as u8) || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) {
                        return false;
                    }
                    if self.inputs.iter().filter(|x| x.kind == 1).count() > 1 {
                        return false;
                    }
                }
                2 | 3 => {
                    if i.p0 > 8 || !self.has_id(i.p0 as u8) || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) {
                        return false;
                    }
                    let t = self.kind_targets(i.kind);
                    if t.iter().filter(|x| **x == i.p0).count() != 1 {
                        return false;
                    }
                }
                4 => {
                    if i.p0 > 3 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) {
                        return false;
                    }
                }
                _ => return false,
            }
        }
        true
    }

    /// Structural size for the one-step shrinker: every zeroable field
    /// contributes at most 1, so a candidate that clears one is strictly
    /// smaller (Ephyra rejects non-shrinking candidates, A2-1089).
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| match i.kind {
                0 => {
                    1 + (i.p1 / 6) as u64
                        + (i.p2 != DCT_NONE) as u64
                        + (i.p3 > 0) as u64
                        + (i.p4 > 0) as u64
                        + (i.p5 > 0) as u64
                        + (i.p6 != DCT_NONE) as u64
                        + i.p7 as u64
                }
                _ => 1,
            }).sum::<u64>()
    }
}

/// One tripwire per `dead_code_trampolines::DCT_MUTATIONS` family.
pub fn dct_witness_inputs() -> Vec<DctInput> {
    vec![
        // RT_0: vector/dispatch/cell rooted, calls RT_7 and comments RT_6.
        DctInput::new(0, 0, 33, 7, 0, 0, 0, 6, 1),
        // RT_1: dead VR_INS (allowlist keeps it out of findings).
        DctInput::new(0, 1, 30, DCT_NONE, 0, 1, 0, DCT_NONE, 0),
        // RT_2: dead LP_BYEDET (A2-1490 retired the entry: must be flagged).
        DctInput::new(0, 2, 30, DCT_NONE, 0, 2, 0, DCT_NONE, 0),
        // RT_3: unreferenced KSEG_CALL trampoline, target RT_4 sym form.
        DctInput::new(0, 3, 16, 4, 1, 0, 0, DCT_NONE, 0),
        // RT_4: live only through RT_3's trampoline root.
        DctInput::new(0, 4, 60, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
        // RT_5: gap trampoline (nop between jsr and da RT_6): NOT rooted.
        DctInput::new(0, 5, 19, DCT_NONE, 4, 0, 0, 6, 0),
        // RT_6: dead below the 16 B floor: must stay dead_small despite
        // RT_0's comment mention and RT_5's gap operand.
        DctInput::new(0, 6, 12, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
        // RT_7: fall-through head in the chain file (called by RT_0).
        DctInput::new(0, 7, 6, DCT_NONE, 0, 0, 1, DCT_NONE, 0),
        // RT_8: reachable only by RT_7's fall-through (no root names it).
        DctInput::new(0, 8, 60, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
        DctInput::new(1, 0, 0, 0, 0, 0, 0, 0, 0),   // vector root -> RT_0
        DctInput::new(2, 4, 0, 0, 0, 0, 0, 0, 0),   // dispatch root -> RT_4
        DctInput::new(3, 0, 0, 0, 0, 0, 0, 0, 0),   // cell root -> RT_0
        DctInput::new(4, 2, 0, 0, 0, 0, 0, 0, 0),   // two extra dead island labels
    ]
}

fn dct_target(g: &mut Source, ids: &[u8], exclude: u8, none_ok: bool) -> u32 {
    if none_ok && g.int(0u32..4) == 0 {
        return DCT_NONE;
    }
    let pool: Vec<u8> = ids.iter().copied().filter(|x| *x != exclude).collect();
    if pool.is_empty() {
        return DCT_NONE;
    }
    pool[g.int(0usize..pool.len())] as u32
}

fn dct_input(g: &mut Source) -> DctInput {
    let n = g.int(2u32..=9) as u8;
    let ids: Vec<u8> = (0..n).collect();
    let id = ids[g.int(0usize..ids.len())];
    let last: Vec<u8> = if n == 9 { vec![7, 8] } else { vec![n - 1] };
    let nonlast: Vec<u8> = ids.iter().copied().filter(|x| *x != id).collect();
    let fam = g.int(0u32..7);
    let (p2, ok_fam) = match fam {
        3 => {
            let pool: Vec<u8> = last.iter().copied().filter(|x| *x != id).collect();
            if pool.is_empty() {
                (DCT_NONE, 4)
            } else {
                (pool[g.int(0usize..pool.len())] as u32, 3)
            }
        }
        4 | 5 => (DCT_NONE, fam),
        0 => (dct_target(g, &ids, id, true), fam),
        _ => {
            if nonlast.is_empty() {
                (DCT_NONE, 4)
            } else {
                (nonlast[g.int(0usize..nonlast.len())] as u32, fam)
            }
        }
    };
    let p5 = if id == 7 && n == 9 && ok_fam == 0 && g.int(0u32..4) == 0 {
        1
    } else if g.int(0u32..3) == 0 {
        2
    } else {
        0
    };
    let p6 = dct_target(g, &ids, id, false);
    let mention = if p6 != DCT_NONE && g.int(0u32..2) == 1 { 1 } else { 0 };
    let p4 = if id == 1 && g.int(0u32..3) == 0 {
        1
    } else if id == 2 && g.int(0u32..3) == 0 {
        2
    } else {
        0
    };
    DctInput::new(0, id as u32, g.int(6u32..=60), p2, ok_fam, p4, p5, p6, mention)
}

fn gen_dct(g: &mut Source) -> DctCase {
    let mut inputs: Vec<DctInput> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = dct_witness_inputs(),
        1 => {
            let n = g.int(1u32..=9) as usize;
            let ids: Vec<u8> = (0..n as u8).collect();
            for id in ids {
                if id == 1 {
                    inputs.push(DctInput::new(0, 1, 30, DCT_NONE, 0, if g.int(0u32..2) == 0 { 1 } else { 0 }, 0, DCT_NONE, 0));
                } else {
                    inputs.push(DctInput::new(0, id as u32, g.int(6u32..=60), DCT_NONE, 0, 0, 0, DCT_NONE, 0));
                }
            }
        }
        2 => {
            let n = g.int(1u32..=9) as usize;
            let ids: Vec<u8> = (0..n as u8).collect();
            for id in ids {
                let mut i = dct_input(g);
                i.p0 = id as u32;
                inputs.push(i);
            }
        }
        _ => {
            let n = g.int(1u32..=DCT_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(dct_input(g));
            }
        }
    }
    inputs.truncate(DCT_MAX_INPUTS);
    let case = DctCase { inputs };
    if case.in_support() {
        case
    } else {
        DctCase { inputs: dct_witness_inputs() }
    }
}

fn shrink_dct(c: &DctCase, visitor: &mut dyn FnMut(DctCase) -> ControlFlow<()>) -> ControlFlow<()> {
    // One-step candidates only, never the input itself (A2-1089). Every
    // in-support case carries a routine, and its `p1` floor/size edit is
    // always in support and always different, so a candidate always exists.
    let parent = c.clone();
    let parent_size = c.size();
    let emit = |cand: DctCase, visitor: &mut dyn FnMut(DctCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != parent && cand.size() < parent_size && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        let mut cand = c.clone();
        cand.inputs.pop();
        emit(cand, visitor)?;
    }
    for idx in 0..c.inputs.len() {
        let orig = c.inputs[idx];
        if orig.p1 > 6 {
            let mut cand = c.clone();
            cand.inputs[idx].p1 = 6;
            emit(cand, visitor)?;
        }
        if orig.kind != 0 {
            continue;
        }
        for field in 2..=7usize {
            let mut cand = c.clone();
            match field {
                2 if orig.p2 != DCT_NONE => cand.inputs[idx].p2 = DCT_NONE,
                3 if orig.p3 > 0 => cand.inputs[idx].p3 = 0,
                4 if orig.p4 > 0 => cand.inputs[idx].p4 = 0,
                5 if orig.p5 > 0 => cand.inputs[idx].p5 = 0,
                6 if orig.p6 != DCT_NONE => cand.inputs[idx].p6 = DCT_NONE,
                7 if orig.p7 > 0 => cand.inputs[idx].p7 = 0,
                _ => continue,
            }
            emit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_dct(c: &DctCase, g: &mut Source) -> DctCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        match g.int(0u32..3) {
            0 => m.inputs[i] = dct_input(g),
            1 => m.inputs[i].p1 = g.int(6u32..=60),
            _ => m.inputs[i].p7 ^= 1,
        }
    } else if m.inputs.len() < DCT_MAX_INPUTS {
        m.inputs.push(dct_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the dead_code_trampolines slice, shrinker/mutator attached.
pub fn dct_gen() -> impl ephyra::Gen<Value = DctCase> {
    gen_dct.with_shrink(shrink_dct).with_mutate(mutate_dct).boxed()
}

/// The one-step shrink candidates for a case (A2-1089 regression: every
/// candidate is in support, different and strictly smaller).
pub fn dct_shrink_candidates(c: &DctCase) -> Vec<DctCase> {
    let mut v = Vec::new();
    let _ = shrink_dct(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

// ---------------------------------------------------------------
// ROCK-94 `rc3_p0_fixes` (A2-1496): A2-1492 physical RC3 fix inputs.
//   kind 0: cogs engine op sequence (garbage/zero opens, close, second)
//   kind 1: lease op sequence (acquire/release/break on a real file)
//   kind 2: /etc/inetd.conf text scenario (comment header + services)
// ---------------------------------------------------------------

/// Upper bound on inputs per `Rc3Case`.
pub const RC3_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Rc3Input {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl Rc3Input {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Rc3Input {
        Rc3Input { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Rc3Case {
    pub inputs: Vec<Rc3Input>,
}

impl Rc3Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > RC3_MAX_INPUTS {
            return false;
        }
        let engines = self.inputs.iter().filter(|i| i.kind == 0).count();
        let leases = self.inputs.iter().filter(|i| i.kind == 1).count();
        let configs = self.inputs.iter().filter(|i| i.kind == 2).count();
        if engines > 12 || leases > 12 || configs > 4 {
            return false;
        }
        let mut services = 0u32;
        for i in &self.inputs {
            match i.kind {
                0 => {
                    if i.p0 > 5 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) {
                        return false;
                    }
                }
                1 => {
                    if i.p0 > 6 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) {
                        return false;
                    }
                }
                2 => {
                    if i.p0 > 3000 || !(1..=3).contains(&i.p1) || i.p2 > 1 || i.p3 > 2 || i.p4 > 1 {
                        return false;
                    }
                    if i.p5 < 1 || i.p5 > 60000 || !(1..=4).contains(&i.p6) || i.p7 > 400 {
                        return false;
                    }
                    if i.p5 + i.p1 > 65535 {
                        return false;
                    }
                    if i.p0 + i.p7 + i.p1 * 200 > 4000 {
                        return false;
                    }
                    services += i.p1;
                }
                _ => return false,
            }
        }
        services <= 4
    }

    /// Structural size for the one-step shrinker (A2-1089): every
    /// candidate that clears a field must be strictly smaller.
    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| match i.kind {
                0 | 1 => 1 + i.p0 as u64,
                _ => {
                    1 + (i.p0 / 64) as u64 + i.p1 as u64 + i.p2 as u64 + i.p3 as u64
                        + i.p4 as u64 + (i.p5 / 1024) as u64 + i.p6 as u64 + (i.p7 / 64) as u64
                }
            }).sum::<u64>()
    }
}

/// One tripwire per `rc3_p0_fixes::RC3_MUTATIONS` family.
pub fn rc3_witness_inputs() -> Vec<Rc3Input> {
    vec![
        // Engine: garbage stack aq opens, a second opener is EBUSY,
        // a close releases so the next open succeeds.
        Rc3Input::new(0, 0, 0, 0, 0, 0, 0, 0, 0),
        Rc3Input::new(0, 3, 0, 0, 0, 0, 0, 0, 0),
        Rc3Input::new(0, 2, 0, 0, 0, 0, 0, 0, 0),
        Rc3Input::new(0, 3, 0, 0, 0, 0, 0, 0, 0),
        Rc3Input::new(0, 4, 0, 0, 0, 0, 0, 0, 0),
        // Lease: acquire, EBUSY, release, re-acquire, break, break-absent.
        Rc3Input::new(1, 0, 0, 0, 0, 0, 0, 0, 0),
        Rc3Input::new(1, 1, 0, 0, 0, 0, 0, 0, 0),
        Rc3Input::new(1, 2, 0, 0, 0, 0, 0, 0, 0),
        Rc3Input::new(1, 4, 0, 0, 0, 0, 0, 0, 0),
        Rc3Input::new(1, 3, 0, 0, 0, 0, 0, 0, 0),
        Rc3Input::new(1, 5, 0, 0, 0, 0, 0, 0, 0),
        // Inetd: the shipped-conf shape (service past byte 1200), plus a
        // high-bit CRLF file and a small multi-service config.
        Rc3Input::new(2, 1500, 1, 0, 0, 0, 2323, 2, 0),
        Rc3Input::new(2, 0, 2, 1, 1, 1, 23, 1, 200),
        Rc3Input::new(2, 100, 1, 0, 2, 0, 80, 4, 50),
    ]
}

fn rc3_input(g: &mut Source) -> Rc3Input {
    match g.int(0u32..3) {
        0 => Rc3Input::new(0, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
        1 => Rc3Input::new(1, g.int(0u32..7), 0, 0, 0, 0, 0, 0, 0),
        _ => Rc3Input::new(
            2,
            g.int(0u32..3001),
            g.int(1u32..4),
            g.int(0u32..2),
            g.int(0u32..3),
            g.int(0u32..2),
            g.int(1u32..60001),
            g.int(1u32..5),
            g.int(0u32..401),
        ),
    }
}

fn gen_rc3(g: &mut Source) -> Rc3Case {
    let mut inputs: Vec<Rc3Input> = Vec::new();
    match g.int(0u32..5) {
        0 => inputs = rc3_witness_inputs(),
        1 => {
            // engine story then lease story
            for op in [0u32, 3, 2, 3, 4] {
                inputs.push(Rc3Input::new(0, op, 0, 0, 0, 0, 0, 0, 0));
            }
            for op in [0u32, 1, 2, 4, 3, 5] {
                inputs.push(Rc3Input::new(1, op, 0, 0, 0, 0, 0, 0, 0));
            }
        }
        2 => inputs.push(Rc3Input::new(
            2,
            g.int(0u32..3001),
            g.int(1u32..4),
            g.int(0u32..2),
            g.int(0u32..3),
            g.int(0u32..2),
            g.int(1u32..60001),
            g.int(1u32..5),
            g.int(0u32..401),
        )),
        _ => {
            let n = g.int(1u32..=RC3_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(rc3_input(g));
            }
        }
    }
    inputs.truncate(RC3_MAX_INPUTS);
    let case = Rc3Case { inputs };
    if case.in_support() {
        case
    } else {
        Rc3Case { inputs: rc3_witness_inputs() }
    }
}

fn shrink_rc3(c: &Rc3Case, visitor: &mut dyn FnMut(Rc3Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let parent = c.clone();
    let parent_size = c.size();
    let emit = |cand: Rc3Case, visitor: &mut dyn FnMut(Rc3Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != parent && cand.size() < parent_size && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        let mut cand = c.clone();
        cand.inputs.pop();
        emit(cand, visitor)?;
    }
    for idx in 0..c.inputs.len() {
        let orig = c.inputs[idx];
        let fields: &[(usize, u32)] = match orig.kind {
            0 | 1 => &[(0, 0)],
            _ => &[
                (0, 0),
                (2, 0),
                (3, 0),
                (4, 0),
                (7, 0),
            ],
        };
        for (field, val) in fields {
            let mut cand = c.clone();
            let f = match field {
                0 => &mut cand.inputs[idx].p0,
                2 => &mut cand.inputs[idx].p2,
                3 => &mut cand.inputs[idx].p3,
                4 => &mut cand.inputs[idx].p4,
                _ => &mut cand.inputs[idx].p7,
            };
            if *f == *val {
                continue;
            }
            *f = *val;
            emit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_rc3(c: &Rc3Case, g: &mut Source) -> Rc3Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        match g.int(0u32..2) {
            0 => m.inputs[i] = rc3_input(g),
            _ => m.inputs[i].p0 = g.int(0u32..3001),
        }
    } else if m.inputs.len() < RC3_MAX_INPUTS {
        m.inputs.push(rc3_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the rc3_p0_fixes slice, shrinker/mutator attached.
pub fn rc3_gen() -> impl ephyra::Gen<Value = Rc3Case> {
    gen_rc3.with_shrink(shrink_rc3).with_mutate(mutate_rc3).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn rc3_shrink_candidates(c: &Rc3Case) -> Vec<Rc3Case> {
    let mut v = Vec::new();
    let _ = shrink_rc3(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `CabCase` (ROCK-95, A2-1500).
pub const CAB_MAX_INPUTS: usize = 17;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CabInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl CabInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> CabInput {
        CabInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CabCase {
    pub inputs: Vec<CabInput>,
}

impl CabCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > CAB_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            match i.kind {
                0 => if i.p0 > 11 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                1 => if i.p0 > 12 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                2 => if i.p0 > 255 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                3 => if i.p0 > 3 || i.p2 > 20_000_000 || [i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                4 => if i.p0 > 7 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                5 => if i.p0 > 3 || i.p1 > 255 || i.p2 > 20_000_000 || i.p3 > 1 || [i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                _ => return false,
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| {
                1 + (i.p0 > 0) as u64 + (i.p1 > 0) as u64 + (i.p2 > 0) as u64 + (i.p3 > 0) as u64
                    + (i.p0 / 16) as u64 + (i.p1 / 1024) as u64 + (i.p2 / 65536) as u64 + (i.p3 / 1024) as u64
            }).sum::<u64>()
    }
}

/// One tripwire per ROCK-95 mutation family.
pub fn cab_witness_inputs() -> Vec<CabInput> {
    // Exactly CAB_MAX_INPUTS: one tripwire per mutation family, so the
    // witness case (and the gen fallback) carries every killer.
    vec![
        CabInput::new(0, 7, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(0, 0, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(1, 1, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(1, 2, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(1, 4, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(1, 6, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(1, 9, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(1, 10, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(2, 0x83, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(2, 0x85, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(3, 2, 0, 18000, 0, 0, 0, 0, 0),
        CabInput::new(3, 0, 100, 5000, 0, 0, 0, 0, 0),
        CabInput::new(3, 2, 1000, 61, 0, 0, 0, 0, 0),
        CabInput::new(3, 1, 0xFFFF_FFF0, 100, 0, 0, 0, 0, 0),
        CabInput::new(4, 0, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(4, 4, 0, 0, 0, 0, 0, 0, 0),
        CabInput::new(5, 1, 0x83, 100, 1, 0, 0, 0, 0),
    ]
}

fn cab_input(g: &mut Source) -> CabInput {
    match g.int(0u32..6) {
        0 => CabInput::new(0, g.int(0u32..12), 0, 0, 0, 0, 0, 0, 0),
        1 => CabInput::new(1, g.int(0u32..13), 0, 0, 0, 0, 0, 0, 0),
        2 => CabInput::new(2, g.int(0u32..256), 0, 0, 0, 0, 0, 0, 0),
        3 => CabInput::new(3, g.int(0u32..4), g.int(0u32..=0xFFFF_FFFF), g.int(0u32..20_000_001), 0, 0, 0, 0, 0),
        4 => CabInput::new(4, g.int(0u32..8), 0, 0, 0, 0, 0, 0, 0),
        _ => CabInput::new(5, g.int(0u32..4), g.int(0u32..256), g.int(0u32..20_000_001), g.int(0u32..2), 0, 0, 0, 0),
    }
}

fn gen_cab(g: &mut Source) -> CabCase {
    let mut inputs: Vec<CabInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = cab_witness_inputs(),
        _ => {
            let n = g.int(1u32..=CAB_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(cab_input(g));
            }
        }
    }
    inputs.truncate(CAB_MAX_INPUTS);
    let case = CabCase { inputs };
    if case.in_support() {
        case
    } else {
        CabCase { inputs: cab_witness_inputs()[..CAB_MAX_INPUTS].to_vec() }
    }
}

fn shrink_cab(c: &CabCase, visitor: &mut dyn FnMut(CabCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let parent = c.clone();
    let parent_size = c.size();
    let emit = |cand: CabCase, visitor: &mut dyn FnMut(CabCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != parent && cand.size() < parent_size && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        let mut cand = c.clone();
        cand.inputs.pop();
        emit(cand, visitor)?;
    }
    for idx in 0..c.inputs.len() {
        for field in 0..4usize {
            let mut cand = c.clone();
            let f = match field {
                0 => &mut cand.inputs[idx].p0,
                1 => &mut cand.inputs[idx].p1,
                2 => &mut cand.inputs[idx].p2,
                _ => &mut cand.inputs[idx].p3,
            };
            if *f == 0 {
                continue;
            }
            *f = 0;
            emit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_cab(c: &CabCase, g: &mut Source) -> CabCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = cab_input(g);
    } else if m.inputs.len() < CAB_MAX_INPUTS {
        m.inputs.push(cab_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the crt_auto_blank_contract slice, shrinker/mutator attached.
pub fn cab_gen() -> impl ephyra::Gen<Value = CabCase> {
    gen_cab.with_shrink(shrink_cab).with_mutate(mutate_cab).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn cab_shrink_candidates(c: &CabCase) -> Vec<CabCase> {
    let mut v = Vec::new();
    let _ = shrink_cab(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `XtCase` (ROCK-96, A2-1504).
pub const XT_MAX_INPUTS: usize = 17;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct XtInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl XtInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> XtInput {
        XtInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct XtCase {
    pub inputs: Vec<XtInput>,
}

impl XtCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > XT_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            let p0_max = match i.kind {
                0 => 1,
                1 | 2 | 3 => 2,
                4 => 0,
                5 => 5,
                _ => return false,
            };
            if i.p0 > p0_max || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) {
                return false;
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-96 mutation family (12 inputs, all scenarios).
pub fn xt_witness_inputs() -> Vec<XtInput> {
    vec![
        XtInput::new(0, 0, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(0, 1, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(1, 0, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(1, 1, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(1, 2, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(2, 0, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(2, 1, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(2, 2, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(3, 0, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(3, 1, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(3, 2, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(4, 0, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(5, 0, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(5, 2, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(5, 3, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(5, 4, 0, 0, 0, 0, 0, 0, 0),
        XtInput::new(5, 5, 0, 0, 0, 0, 0, 0, 0),
    ]
}

fn xt_input(g: &mut Source) -> XtInput {
    match g.int(0u32..6) {
        0 => XtInput::new(0, g.int(0u32..2), 0, 0, 0, 0, 0, 0, 0),
        1 => XtInput::new(1, g.int(0u32..3), 0, 0, 0, 0, 0, 0, 0),
        2 => XtInput::new(2, g.int(0u32..3), 0, 0, 0, 0, 0, 0, 0),
        3 => XtInput::new(3, g.int(0u32..3), 0, 0, 0, 0, 0, 0, 0),
        4 => XtInput::new(4, 0, 0, 0, 0, 0, 0, 0, 0),
        _ => XtInput::new(5, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_xt(g: &mut Source) -> XtCase {
    let mut inputs: Vec<XtInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = xt_witness_inputs(),
        _ => {
            let n = g.int(1u32..=XT_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(xt_input(g));
            }
        }
    }
    inputs.truncate(XT_MAX_INPUTS);
    let case = XtCase { inputs };
    if case.in_support() {
        case
    } else {
        XtCase { inputs: xt_witness_inputs() }
    }
}

fn shrink_xt(c: &XtCase, visitor: &mut dyn FnMut(XtCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let parent = c.clone();
    let parent_size = c.size();
    let emit = |cand: XtCase, visitor: &mut dyn FnMut(XtCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != parent && cand.size() < parent_size && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        let mut cand = c.clone();
        cand.inputs.pop();
        emit(cand, visitor)?;
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        emit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_xt(c: &XtCase, g: &mut Source) -> XtCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = xt_input(g);
    } else if m.inputs.len() < XT_MAX_INPUTS {
        m.inputs.push(xt_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogs_xport_lifetime_contract slice, shrinker/mutator attached.
pub fn xt_gen() -> impl ephyra::Gen<Value = XtCase> {
    gen_xt.with_shrink(shrink_xt).with_mutate(mutate_xt).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn xt_shrink_candidates(c: &XtCase) -> Vec<XtCase> {
    let mut v = Vec::new();
    let _ = shrink_xt(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `OtCase` (ROCK-97, A2-1511).
pub const OT_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct OtInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl OtInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> OtInput {
        OtInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct OtCase {
    pub inputs: Vec<OtInput>,
}

impl OtCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > OT_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            match i.kind {
                0 => if i.p0 > 3 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                1 => if i.p0 > 4 || i.p1 > 2 || [i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                2 | 3 => if [i.p0, i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                _ => return false,
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + (i.p1 > 0) as u64 + i.p0 as u64 + i.p1 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-97 mutation family (15 inputs).
pub fn ot_witness_inputs() -> Vec<OtInput> {
    vec![
        OtInput::new(0, 1, 0, 0, 0, 0, 0, 0, 0),
        OtInput::new(0, 2, 0, 0, 0, 0, 0, 0, 0),
        OtInput::new(1, 0, 0, 0, 0, 0, 0, 0, 0),
        OtInput::new(1, 0, 1, 0, 0, 0, 0, 0, 0),
        OtInput::new(1, 0, 2, 0, 0, 0, 0, 0, 0),
        OtInput::new(1, 1, 1, 0, 0, 0, 0, 0, 0),
        OtInput::new(1, 1, 2, 0, 0, 0, 0, 0, 0),
        OtInput::new(1, 2, 0, 0, 0, 0, 0, 0, 0),
        OtInput::new(1, 2, 1, 0, 0, 0, 0, 0, 0),
        OtInput::new(1, 3, 0, 0, 0, 0, 0, 0, 0),
        OtInput::new(1, 3, 2, 0, 0, 0, 0, 0, 0),
        OtInput::new(1, 4, 1, 0, 0, 0, 0, 0, 0),
        OtInput::new(1, 4, 2, 0, 0, 0, 0, 0, 0),
        OtInput::new(2, 0, 0, 0, 0, 0, 0, 0, 0),
        OtInput::new(3, 0, 0, 0, 0, 0, 0, 0, 0),
    ]
}

fn ot_input(g: &mut Source) -> OtInput {
    match g.int(0u32..4) {
        0 => OtInput::new(0, g.int(0u32..4), 0, 0, 0, 0, 0, 0, 0),
        1 => OtInput::new(1, g.int(0u32..5), g.int(0u32..3), 0, 0, 0, 0, 0, 0),
        2 => OtInput::new(2, 0, 0, 0, 0, 0, 0, 0, 0),
        _ => OtInput::new(3, 0, 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_ot(g: &mut Source) -> OtCase {
    let mut inputs: Vec<OtInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = ot_witness_inputs(),
        _ => {
            let n = g.int(1u32..=OT_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(ot_input(g));
            }
        }
    }
    inputs.truncate(OT_MAX_INPUTS);
    let case = OtCase { inputs };
    if case.in_support() {
        case
    } else {
        OtCase { inputs: ot_witness_inputs() }
    }
}

fn shrink_ot(c: &OtCase, visitor: &mut dyn FnMut(OtCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let parent = c.clone();
    let parent_size = c.size();
    let emit = |cand: OtCase, visitor: &mut dyn FnMut(OtCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != parent && cand.size() < parent_size && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        let mut cand = c.clone();
        cand.inputs.pop();
        emit(cand, visitor)?;
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p1 > 0 {
            let mut cand = c.clone();
            cand.inputs[idx].p1 = 0;
            emit(cand, visitor)?;
        }
        if c.inputs[idx].p0 > 0 {
            let mut cand = c.clone();
            cand.inputs[idx].p0 = 0;
            emit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_ot(c: &OtCase, g: &mut Source) -> OtCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = ot_input(g);
    } else if m.inputs.len() < OT_MAX_INPUTS {
        m.inputs.push(ot_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the oft_tag_ksock_pty_contract slice, shrinker/mutator attached.
pub fn ot_gen() -> impl ephyra::Gen<Value = OtCase> {
    gen_ot.with_shrink(shrink_ot).with_mutate(mutate_ot).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn ot_shrink_candidates(c: &OtCase) -> Vec<OtCase> {
    let mut v = Vec::new();
    let _ = shrink_ot(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `HnCase` (ROCK-98, A2-1517).
pub const HN_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HnInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl HnInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> HnInput {
        HnInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HnCase {
    pub inputs: Vec<HnInput>,
}

impl HnCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > HN_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            let p0_max = match i.kind {
                0 => 5,
                1 | 2 => 4,
                _ => return false,
            };
            if i.p0 > p0_max || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) {
                return false;
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-98 probe family (16 inputs: every probe).
pub fn hn_witness_inputs() -> Vec<HnInput> {
    let mut v = Vec::new();
    for p0 in 0..=5 {
        v.push(HnInput::new(0, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=4 {
        v.push(HnInput::new(1, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=4 {
        v.push(HnInput::new(2, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    v
}

fn hn_input(g: &mut Source) -> HnInput {
    match g.int(0u32..3) {
        0 => HnInput::new(0, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
        1 => HnInput::new(1, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        _ => HnInput::new(2, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_hn(g: &mut Source) -> HnCase {
    let mut inputs: Vec<HnInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = hn_witness_inputs(),
        _ => {
            let n = g.int(1u32..=HN_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(hn_input(g));
            }
        }
    }
    inputs.truncate(HN_MAX_INPUTS);
    let case = HnCase { inputs };
    if case.in_support() {
        case
    } else {
        HnCase { inputs: hn_witness_inputs() }
    }
}

fn shrink_hn(c: &HnCase, visitor: &mut dyn FnMut(HnCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let parent = c.clone();
    let parent_size = c.size();
    let emit = |cand: HnCase, visitor: &mut dyn FnMut(HnCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != parent && cand.size() < parent_size && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        let mut cand = c.clone();
        cand.inputs.pop();
        emit(cand, visitor)?;
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        emit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_hn(c: &HnCase, g: &mut Source) -> HnCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = hn_input(g);
    } else if m.inputs.len() < HN_MAX_INPUTS {
        m.inputs.push(hn_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the cogs_xport_lifetime_harness_contract slice, shrinker/mutator attached.
pub fn hn_gen() -> impl ephyra::Gen<Value = HnCase> {
    gen_hn.with_shrink(shrink_hn).with_mutate(mutate_hn).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn hn_shrink_candidates(c: &HnCase) -> Vec<HnCase> {
    let mut v = Vec::new();
    let _ = shrink_hn(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `CwCase` (ROCK-99, A2-1520).
pub const CW_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CwInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl CwInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> CwInput {
        CwInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CwCase {
    pub inputs: Vec<CwInput>,
}

impl CwCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > CW_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            let p0_max = match i.kind {
                0 => 5,
                1 => 4,
                2 => 2,
                _ => return false,
            };
            if i.p0 > p0_max || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) {
                return false;
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-99 probe family (14 inputs: every probe).
pub fn cw_witness_inputs() -> Vec<CwInput> {
    let mut v = Vec::new();
    for p0 in 0..=5 {
        v.push(CwInput::new(0, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=4 {
        v.push(CwInput::new(1, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=2 {
        v.push(CwInput::new(2, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    v
}

fn cw_input(g: &mut Source) -> CwInput {
    match g.int(0u32..3) {
        0 => CwInput::new(0, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
        1 => CwInput::new(1, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        _ => CwInput::new(2, g.int(0u32..3), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_cw(g: &mut Source) -> CwCase {
    let mut inputs: Vec<CwInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = cw_witness_inputs(),
        _ => {
            let n = g.int(1u32..=CW_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(cw_input(g));
            }
        }
    }
    inputs.truncate(CW_MAX_INPUTS);
    let case = CwCase { inputs };
    if case.in_support() {
        case
    } else {
        CwCase { inputs: cw_witness_inputs() }
    }
}

fn shrink_cw(c: &CwCase, visitor: &mut dyn FnMut(CwCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let parent = c.clone();
    let parent_size = c.size();
    let emit = |cand: CwCase, visitor: &mut dyn FnMut(CwCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != parent && cand.size() < parent_size && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        let mut cand = c.clone();
        cand.inputs.pop();
        emit(cand, visitor)?;
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        emit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_cw(c: &CwCase, g: &mut Source) -> CwCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = cw_input(g);
    } else if m.inputs.len() < CW_MAX_INPUTS {
        m.inputs.push(cw_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the crt_auto_blank_wake_contract slice, shrinker/mutator attached.
pub fn cw_gen() -> impl ephyra::Gen<Value = CwCase> {
    gen_cw.with_shrink(shrink_cw).with_mutate(mutate_cw).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn cw_shrink_candidates(c: &CwCase) -> Vec<CwCase> {
    let mut v = Vec::new();
    let _ = shrink_cw(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `PspCase` (ROCK-100, A2-1525).
pub const PSP_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PspInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl PspInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> PspInput {
        PspInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PspCase {
    pub inputs: Vec<PspInput>,
}

impl PspCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > PSP_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            let p0_max = match i.kind {
                0 => 5,
                1 => 2,
                2 => 4,
                _ => return false,
            };
            if i.p0 > p0_max || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) {
                return false;
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-100 probe family (14 inputs: every probe).
pub fn psp_witness_inputs() -> Vec<PspInput> {
    let mut v = Vec::new();
    for p0 in 0..=5 {
        v.push(PspInput::new(0, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=2 {
        v.push(PspInput::new(1, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=4 {
        v.push(PspInput::new(2, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    v
}

fn psp_input(g: &mut Source) -> PspInput {
    match g.int(0u32..3) {
        0 => PspInput::new(0, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
        1 => PspInput::new(1, g.int(0u32..3), 0, 0, 0, 0, 0, 0, 0),
        _ => PspInput::new(2, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_psp(g: &mut Source) -> PspCase {
    let mut inputs: Vec<PspInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = psp_witness_inputs(),
        _ => {
            let n = g.int(1u32..=PSP_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(psp_input(g));
            }
        }
    }
    inputs.truncate(PSP_MAX_INPUTS);
    let case = PspCase { inputs };
    if case.in_support() {
        case
    } else {
        PspCase { inputs: psp_witness_inputs() }
    }
}

fn shrink_psp(c: &PspCase, visitor: &mut dyn FnMut(PspCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let parent = c.clone();
    let parent_size = c.size();
    let emit = |cand: PspCase, visitor: &mut dyn FnMut(PspCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != parent && cand.size() < parent_size && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        let mut cand = c.clone();
        cand.inputs.pop();
        emit(cand, visitor)?;
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        emit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_psp(c: &PspCase, g: &mut Source) -> PspCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = psp_input(g);
    } else if m.inputs.len() < PSP_MAX_INPUTS {
        m.inputs.push(psp_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the pty_sync_ptmp_contract slice, shrinker/mutator attached.
pub fn psp_gen() -> impl ephyra::Gen<Value = PspCase> {
    gen_psp.with_shrink(shrink_psp).with_mutate(mutate_psp).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn psp_shrink_candidates(c: &PspCase) -> Vec<PspCase> {
    let mut v = Vec::new();
    let _ = shrink_psp(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `PcgCase` (ROCK-101, A2-1527).
pub const PCG_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PcgInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl PcgInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> PcgInput {
        PcgInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PcgCase {
    pub inputs: Vec<PcgInput>,
}

impl PcgCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > PCG_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            match i.kind {
                0 => if i.p0 > 5 || i.p1 > 1 || [i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                1 => if i.p0 > 6 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                2 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                _ => return false,
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + (i.p1 > 0) as u64 + i.p0 as u64 + i.p1 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-101 probe family (13 inputs).
pub fn pcg_witness_inputs() -> Vec<PcgInput> {
    vec![
        PcgInput::new(0, 0, 1, 0, 0, 0, 0, 0, 0),
        PcgInput::new(0, 0, 0, 0, 0, 0, 0, 0, 0),
        PcgInput::new(0, 1, 1, 0, 0, 0, 0, 0, 0),
        PcgInput::new(0, 2, 1, 0, 0, 0, 0, 0, 0),
        PcgInput::new(0, 3, 0, 0, 0, 0, 0, 0, 0),
        PcgInput::new(0, 4, 0, 0, 0, 0, 0, 0, 0),
        PcgInput::new(0, 5, 0, 0, 0, 0, 0, 0, 0),
        PcgInput::new(1, 0, 0, 0, 0, 0, 0, 0, 0),
        PcgInput::new(1, 2, 0, 0, 0, 0, 0, 0, 0),
        PcgInput::new(1, 3, 0, 0, 0, 0, 0, 0, 0),
        PcgInput::new(1, 4, 0, 0, 0, 0, 0, 0, 0),
        PcgInput::new(2, 0, 0, 0, 0, 0, 0, 0, 0),
        PcgInput::new(2, 2, 0, 0, 0, 0, 0, 0, 0),
    ]
}

fn pcg_input(g: &mut Source) -> PcgInput {
    match g.int(0u32..3) {
        0 => PcgInput::new(0, g.int(0u32..6), g.int(0u32..2), 0, 0, 0, 0, 0, 0),
        1 => PcgInput::new(1, g.int(0u32..7), 0, 0, 0, 0, 0, 0, 0),
        _ => PcgInput::new(2, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_pcg(g: &mut Source) -> PcgCase {
    let mut inputs: Vec<PcgInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = pcg_witness_inputs(),
        _ => {
            let n = g.int(1u32..=PCG_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(pcg_input(g));
            }
        }
    }
    inputs.truncate(PCG_MAX_INPUTS);
    let case = PcgCase { inputs };
    if case.in_support() {
        case
    } else {
        PcgCase { inputs: pcg_witness_inputs() }
    }
}

fn shrink_pcg(c: &PcgCase, visitor: &mut dyn FnMut(PcgCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let parent = c.clone();
    let parent_size = c.size();
    let emit = |cand: PcgCase, visitor: &mut dyn FnMut(PcgCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != parent && cand.size() < parent_size && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        let mut cand = c.clone();
        cand.inputs.pop();
        emit(cand, visitor)?;
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p1 > 0 {
            let mut cand = c.clone();
            cand.inputs[idx].p1 = 0;
            emit(cand, visitor)?;
        }
        if c.inputs[idx].p0 > 0 {
            let mut cand = c.clone();
            cand.inputs[idx].p0 = 0;
            emit(cand, visitor)?;
        }
    }
    ControlFlow::Continue(())
}

fn mutate_pcg(c: &PcgCase, g: &mut Source) -> PcgCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = pcg_input(g);
    } else if m.inputs.len() < PCG_MAX_INPUTS {
        m.inputs.push(pcg_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the ptmp_clobber_guard_contract slice, shrinker/mutator attached.
pub fn pcg_gen() -> impl ephyra::Gen<Value = PcgCase> {
    gen_pcg.with_shrink(shrink_pcg).with_mutate(mutate_pcg).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn pcg_shrink_candidates(c: &PcgCase) -> Vec<PcgCase> {
    let mut v = Vec::new();
    let _ = shrink_pcg(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `OtpCase` (ROCK-102, A2-1532).
pub const OTP_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct OtpInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl OtpInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> OtpInput {
        OtpInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct OtpCase {
    pub inputs: Vec<OtpInput>,
}

impl OtpCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > OTP_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            let p0_max = match i.kind {
                0 => 5,
                1 => 5,
                2 => 5,
                _ => return false,
            };
            if i.p0 > p0_max || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) {
                return false;
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-102 probe family (14 inputs).
pub fn otp_witness_inputs() -> Vec<OtpInput> {
    let mut v = Vec::new();
    for p0 in 0..=5 {
        v.push(OtpInput::new(0, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in [0, 1, 2, 4] {
        v.push(OtpInput::new(1, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in [0, 1, 2, 4, 5] {
        v.push(OtpInput::new(2, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    v
}

fn otp_input(g: &mut Source) -> OtpInput {
    match g.int(0u32..3) {
        0 => OtpInput::new(0, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
        1 => OtpInput::new(1, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
        _ => OtpInput::new(2, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_otp(g: &mut Source) -> OtpCase {
    let mut inputs: Vec<OtpInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = otp_witness_inputs(),
        _ => {
            let n = g.int(1u32..=OTP_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(otp_input(g));
            }
        }
    }
    inputs.truncate(OTP_MAX_INPUTS);
    let case = OtpCase { inputs };
    if case.in_support() {
        case
    } else {
        OtpCase { inputs: otp_witness_inputs() }
    }
}

fn shrink_otp(c: &OtpCase, visitor: &mut dyn FnMut(OtpCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let parent = c.clone();
    let parent_size = c.size();
    let emit = |cand: OtpCase, visitor: &mut dyn FnMut(OtpCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != parent && cand.size() < parent_size && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        let mut cand = c.clone();
        cand.inputs.pop();
        emit(cand, visitor)?;
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        emit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_otp(c: &OtpCase, g: &mut Source) -> OtpCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = otp_input(g);
    } else if m.inputs.len() < OTP_MAX_INPUTS {
        m.inputs.push(otp_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the oft_tags_and_poll_gate_contract slice, shrinker/mutator attached.
pub fn otp_gen() -> impl ephyra::Gen<Value = OtpCase> {
    gen_otp.with_shrink(shrink_otp).with_mutate(mutate_otp).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn otp_shrink_candidates(c: &OtpCase) -> Vec<OtpCase> {
    let mut v = Vec::new();
    let _ = shrink_otp(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `IdrCase` (ROCK-103, A2-1535).
pub const IDR_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct IdrInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl IdrInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> IdrInput {
        IdrInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct IdrCase {
    pub inputs: Vec<IdrInput>,
}

impl IdrCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > IDR_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            match i.kind {
                0 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                1 => if i.p0 > 17 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                2 => if i.p0 > 5 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                _ => return false,
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-103 probe family (16 inputs).
pub fn idr_witness_inputs() -> Vec<IdrInput> {
    let mut v = Vec::new();
    for p0 in 0..=4 {
        v.push(IdrInput::new(0, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in [0, 2, 15, 16] {
        v.push(IdrInput::new(1, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=5 {
        v.push(IdrInput::new(2, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    v.push(IdrInput::new(1, 17, 0, 0, 0, 0, 0, 0, 0));
    v
}

fn idr_input(g: &mut Source) -> IdrInput {
    match g.int(0u32..3) {
        0 => IdrInput::new(0, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        1 => IdrInput::new(1, g.int(0u32..18), 0, 0, 0, 0, 0, 0, 0),
        _ => IdrInput::new(2, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_idr(g: &mut Source) -> IdrCase {
    let mut inputs: Vec<IdrInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = idr_witness_inputs(),
        _ => {
            let n = g.int(1u32..=IDR_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(idr_input(g));
            }
        }
    }
    inputs.truncate(IDR_MAX_INPUTS);
    let case = IdrCase { inputs };
    if case.in_support() {
        case
    } else {
        IdrCase { inputs: idr_witness_inputs() }
    }
}

fn shrink_idr(c: &IdrCase, visitor: &mut dyn FnMut(IdrCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let parent = c.clone();
    let parent_size = c.size();
    let emit = |cand: IdrCase, visitor: &mut dyn FnMut(IdrCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != parent && cand.size() < parent_size && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        let mut cand = c.clone();
        cand.inputs.pop();
        emit(cand, visitor)?;
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        emit(cand, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_idr(c: &IdrCase, g: &mut Source) -> IdrCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = idr_input(g);
    } else if m.inputs.len() < IDR_MAX_INPUTS {
        m.inputs.push(idr_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the inetd_disconnect_relisten_contract slice, shrinker/mutator attached.
pub fn idr_gen() -> impl ephyra::Gen<Value = IdrCase> {
    gen_idr.with_shrink(shrink_idr).with_mutate(mutate_idr).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn idr_shrink_candidates(c: &IdrCase) -> Vec<IdrCase> {
    let mut v = Vec::new();
    let _ = shrink_idr(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `AfbCase` (ROCK-104, A2-1536).
pub const AFB_MAX_INPUTS: usize = 24;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AfbInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl AfbInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> AfbInput {
        AfbInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AfbCase {
    pub inputs: Vec<AfbInput>,
}

impl AfbCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > AFB_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            match i.kind {
                0 => if i.p0 > 3 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                1 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                2 => if i.p0 > 7 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                _ => return false,
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-104 probe family (17 inputs).
pub fn afb_witness_inputs() -> Vec<AfbInput> {
    let mut v = Vec::new();
    for p0 in 0..=3 {
        v.push(AfbInput::new(0, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=4 {
        v.push(AfbInput::new(1, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=7 {
        v.push(AfbInput::new(2, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    v
}

fn afb_input(g: &mut Source) -> AfbInput {
    match g.int(0u32..3) {
        0 => AfbInput::new(0, g.int(0u32..4), 0, 0, 0, 0, 0, 0, 0),
        1 => AfbInput::new(1, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        _ => AfbInput::new(2, g.int(0u32..8), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_afb(g: &mut Source) -> AfbCase {
    let mut inputs: Vec<AfbInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = afb_witness_inputs(),
        1 => {
            for _ in 0..g.int(0usize..=AFB_MAX_INPUTS) {
                inputs.push(afb_input(g));
            }
            if inputs.is_empty() {
                inputs.push(afb_input(g));
            }
        }
        2 => {
            let n = g.int(1usize..=AFB_MAX_INPUTS);
            for i in 0..n {
                let base = afb_witness_inputs();
                inputs.push(base[i % base.len()]);
            }
        }
        _ => inputs = afb_witness_inputs()[..g.int(1usize..=8)].to_vec(),
    }
    let case = AfbCase { inputs };
    if case.in_support() {
        case
    } else {
        AfbCase { inputs: afb_witness_inputs() }
    }
}

fn shrink_afb(c: &AfbCase, visitor: &mut dyn FnMut(AfbCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: AfbCase, visitor: &mut dyn FnMut(AfbCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() {
            return visitor(cand);
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        for idx in 0..c.inputs.len() {
            let mut cand = c.clone();
            cand.inputs.remove(idx);
            if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
        }
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
    }
    ControlFlow::Continue(())
}

fn mutate_afb(c: &AfbCase, g: &mut Source) -> AfbCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = afb_input(g);
    } else if m.inputs.len() < AFB_MAX_INPUTS {
        m.inputs.push(afb_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the a2prof_folded_and_buildvcs_contract slice, shrinker/mutator attached.
pub fn afb_gen() -> impl ephyra::Gen<Value = AfbCase> {
    gen_afb.with_shrink(shrink_afb).with_mutate(mutate_afb).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn afb_shrink_candidates(c: &AfbCase) -> Vec<AfbCase> {
    let mut v = Vec::new();
    let _ = shrink_afb(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `PoeCase` (ROCK-105, A2-1538).
pub const POE_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PoeInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl PoeInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> PoeInput {
        PoeInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PoeCase {
    pub inputs: Vec<PoeInput>,
}

impl PoeCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > POE_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            match i.kind {
                0 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                1 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                2 => if i.p0 > 5 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                _ => return false,
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-105 probe family (16 inputs).
pub fn poe_witness_inputs() -> Vec<PoeInput> {
    let mut v = Vec::new();
    for p0 in 0..=4 {
        v.push(PoeInput::new(0, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=4 {
        v.push(PoeInput::new(1, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=5 {
        v.push(PoeInput::new(2, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    v
}

fn poe_input(g: &mut Source) -> PoeInput {
    match g.int(0u32..3) {
        0 => PoeInput::new(0, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        1 => PoeInput::new(1, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        _ => PoeInput::new(2, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_poe(g: &mut Source) -> PoeCase {
    let mut inputs: Vec<PoeInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = poe_witness_inputs(),
        _ => {
            let n = g.int(1u32..=POE_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(poe_input(g));
            }
        }
    }
    inputs.truncate(POE_MAX_INPUTS);
    let case = PoeCase { inputs };
    if case.in_support() {
        case
    } else {
        PoeCase { inputs: poe_witness_inputs() }
    }
}

fn shrink_poe(c: &PoeCase, visitor: &mut dyn FnMut(PoeCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: PoeCase, visitor: &mut dyn FnMut(PoeCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() {
            return visitor(cand);
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        for idx in 0..c.inputs.len() {
            let mut cand = c.clone();
            cand.inputs.remove(idx);
            if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
        }
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
    }
    ControlFlow::Continue(())
}

fn mutate_poe(c: &PoeCase, g: &mut Source) -> PoeCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = poe_input(g);
    } else if m.inputs.len() < POE_MAX_INPUTS {
        m.inputs.push(poe_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the pty_open_exclusivity_contract slice, shrinker/mutator attached.
pub fn poe_gen() -> impl ephyra::Gen<Value = PoeCase> {
    gen_poe.with_shrink(shrink_poe).with_mutate(mutate_poe).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn poe_shrink_candidates(c: &PoeCase) -> Vec<PoeCase> {
    let mut v = Vec::new();
    let _ = shrink_poe(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `ImaCase` (ROCK-106, A2-1540).
pub const IMA_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ImaInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl ImaInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> ImaInput {
        ImaInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ImaCase {
    pub inputs: Vec<ImaInput>,
}

impl ImaCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > IMA_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            match i.kind {
                0 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                1 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                2 => if i.p0 > 5 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                _ => return false,
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-106 probe family (16 inputs).
pub fn ima_witness_inputs() -> Vec<ImaInput> {
    let mut v = Vec::new();
    for p0 in 0..=4 {
        v.push(ImaInput::new(0, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=4 {
        v.push(ImaInput::new(1, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=5 {
        v.push(ImaInput::new(2, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    v
}

fn ima_input(g: &mut Source) -> ImaInput {
    match g.int(0u32..3) {
        0 => ImaInput::new(0, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        1 => ImaInput::new(1, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        _ => ImaInput::new(2, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_ima(g: &mut Source) -> ImaCase {
    let mut inputs: Vec<ImaInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = ima_witness_inputs(),
        _ => {
            let n = g.int(1u32..=IMA_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(ima_input(g));
            }
        }
    }
    inputs.truncate(IMA_MAX_INPUTS);
    let case = ImaCase { inputs };
    if case.in_support() {
        case
    } else {
        ImaCase { inputs: ima_witness_inputs() }
    }
}

fn shrink_ima(c: &ImaCase, visitor: &mut dyn FnMut(ImaCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: ImaCase, visitor: &mut dyn FnMut(ImaCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() {
            return visitor(cand);
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        for idx in 0..c.inputs.len() {
            let mut cand = c.clone();
            cand.inputs.remove(idx);
            if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
        }
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
    }
    ControlFlow::Continue(())
}

fn mutate_ima(c: &ImaCase, g: &mut Source) -> ImaCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = ima_input(g);
    } else if m.inputs.len() < IMA_MAX_INPUTS {
        m.inputs.push(ima_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the inetd_multisession_and_pty_audit_contract slice, shrinker/mutator attached.
pub fn ima_gen() -> impl ephyra::Gen<Value = ImaCase> {
    gen_ima.with_shrink(shrink_ima).with_mutate(mutate_ima).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn ima_shrink_candidates(c: &ImaCase) -> Vec<ImaCase> {
    let mut v = Vec::new();
    let _ = shrink_ima(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `BpbCase` (ROCK-107, A2-1542).
pub const BPB_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BpbInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl BpbInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> BpbInput {
        BpbInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BpbCase {
    pub inputs: Vec<BpbInput>,
}

impl BpbCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > BPB_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            match i.kind {
                0 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                1 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                2 => if i.p0 > 5 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                _ => return false,
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-107 probe family (16 inputs).
pub fn bpb_witness_inputs() -> Vec<BpbInput> {
    let mut v = Vec::new();
    for p0 in 0..=4 {
        v.push(BpbInput::new(0, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=4 {
        v.push(BpbInput::new(1, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=5 {
        v.push(BpbInput::new(2, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    v
}

fn bpb_input(g: &mut Source) -> BpbInput {
    match g.int(0u32..3) {
        0 => BpbInput::new(0, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        1 => BpbInput::new(1, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        _ => BpbInput::new(2, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_bpb(g: &mut Source) -> BpbCase {
    let mut inputs: Vec<BpbInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = bpb_witness_inputs(),
        _ => {
            let n = g.int(1u32..=BPB_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(bpb_input(g));
            }
        }
    }
    inputs.truncate(BPB_MAX_INPUTS);
    let case = BpbCase { inputs };
    if case.in_support() {
        case
    } else {
        BpbCase { inputs: bpb_witness_inputs() }
    }
}

fn shrink_bpb(c: &BpbCase, visitor: &mut dyn FnMut(BpbCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: BpbCase, visitor: &mut dyn FnMut(BpbCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() {
            return visitor(cand);
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        for idx in 0..c.inputs.len() {
            let mut cand = c.clone();
            cand.inputs.remove(idx);
            if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
        }
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
    }
    ControlFlow::Continue(())
}

fn mutate_bpb(c: &BpbCase, g: &mut Source) -> BpbCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = bpb_input(g);
    } else if m.inputs.len() < BPB_MAX_INPUTS {
        m.inputs.push(bpb_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the bulkio_page_bound_and_bench_contract slice, shrinker/mutator attached.
pub fn bpb_gen() -> impl ephyra::Gen<Value = BpbCase> {
    gen_bpb.with_shrink(shrink_bpb).with_mutate(mutate_bpb).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn bpb_shrink_candidates(c: &BpbCase) -> Vec<BpbCase> {
    let mut v = Vec::new();
    let _ = shrink_bpb(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `MfrCase` (ROCK-108, A2-1545).
pub const MFR_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MfrInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl MfrInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> MfrInput {
        MfrInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MfrCase {
    pub inputs: Vec<MfrInput>,
}

impl MfrCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > MFR_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            match i.kind {
                0 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                1 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                2 => if i.p0 > 5 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                _ => return false,
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-108 probe family (16 inputs).
pub fn mfr_witness_inputs() -> Vec<MfrInput> {
    let mut v = Vec::new();
    for p0 in 0..=4 {
        v.push(MfrInput::new(0, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=4 {
        v.push(MfrInput::new(1, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=5 {
        v.push(MfrInput::new(2, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    v
}

fn mfr_input(g: &mut Source) -> MfrInput {
    match g.int(0u32..3) {
        0 => MfrInput::new(0, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        1 => MfrInput::new(1, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        _ => MfrInput::new(2, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_mfr(g: &mut Source) -> MfrCase {
    let mut inputs: Vec<MfrInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = mfr_witness_inputs(),
        _ => {
            let n = g.int(1u32..=MFR_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(mfr_input(g));
            }
        }
    }
    inputs.truncate(MFR_MAX_INPUTS);
    let case = MfrCase { inputs };
    if case.in_support() {
        case
    } else {
        MfrCase { inputs: mfr_witness_inputs() }
    }
}

fn shrink_mfr(c: &MfrCase, visitor: &mut dyn FnMut(MfrCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: MfrCase, visitor: &mut dyn FnMut(MfrCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() {
            return visitor(cand);
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        for idx in 0..c.inputs.len() {
            let mut cand = c.clone();
            cand.inputs.remove(idx);
            if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
        }
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
    }
    ControlFlow::Continue(())
}

fn mutate_mfr(c: &MfrCase, g: &mut Source) -> MfrCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = mfr_input(g);
    } else if m.inputs.len() < MFR_MAX_INPUTS {
        m.inputs.push(mfr_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the msh_fork_lc_reload_and_stage_runner_contract slice, shrinker/mutator attached.
pub fn mfr_gen() -> impl ephyra::Gen<Value = MfrCase> {
    gen_mfr.with_shrink(shrink_mfr).with_mutate(mutate_mfr).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn mfr_shrink_candidates(c: &MfrCase) -> Vec<MfrCase> {
    let mut v = Vec::new();
    let _ = shrink_mfr(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `PerCase` (ROCK-109, A2-1548).
pub const PER_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PerInput {
    pub kind: u8,
    pub p0: u32,
    pub p1: u32,
    pub p2: u32,
    pub p3: u32,
    pub p4: u32,
    pub p5: u32,
    pub p6: u32,
    pub p7: u32,
}

impl PerInput {
    fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> PerInput {
        PerInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PerCase {
    pub inputs: Vec<PerInput>,
}

impl PerCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > PER_MAX_INPUTS {
            return false;
        }
        for i in &self.inputs {
            match i.kind {
                0 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                1 => if i.p0 > 4 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                2 => if i.p0 > 5 || [i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7].iter().any(|v| *v != 0) { return false; },
                _ => return false,
            }
        }
        true
    }

    pub fn size(&self) -> u64 {
        self.inputs.len() as u64 * 2
            + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>()
    }
}

/// One tripwire per ROCK-109 probe family (16 inputs).
pub fn per_witness_inputs() -> Vec<PerInput> {
    let mut v = Vec::new();
    for p0 in 0..=4 {
        v.push(PerInput::new(0, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=4 {
        v.push(PerInput::new(1, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    for p0 in 0..=5 {
        v.push(PerInput::new(2, p0, 0, 0, 0, 0, 0, 0, 0));
    }
    v
}

fn per_input(g: &mut Source) -> PerInput {
    match g.int(0u32..3) {
        0 => PerInput::new(0, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        1 => PerInput::new(1, g.int(0u32..5), 0, 0, 0, 0, 0, 0, 0),
        _ => PerInput::new(2, g.int(0u32..6), 0, 0, 0, 0, 0, 0, 0),
    }
}

fn gen_per(g: &mut Source) -> PerCase {
    let mut inputs: Vec<PerInput> = Vec::new();
    match g.int(0u32..4) {
        0 => inputs = per_witness_inputs(),
        _ => {
            let n = g.int(1u32..=PER_MAX_INPUTS as u32);
            for _ in 0..n {
                inputs.push(per_input(g));
            }
        }
    }
    inputs.truncate(PER_MAX_INPUTS);
    let case = PerCase { inputs };
    if case.in_support() {
        case
    } else {
        PerCase { inputs: per_witness_inputs() }
    }
}

fn shrink_per(c: &PerCase, visitor: &mut dyn FnMut(PerCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: PerCase, visitor: &mut dyn FnMut(PerCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() {
            return visitor(cand);
        }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 {
        for idx in 0..c.inputs.len() {
            let mut cand = c.clone();
            cand.inputs.remove(idx);
            if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
        }
    }
    for idx in 0..c.inputs.len() {
        if c.inputs[idx].p0 == 0 {
            continue;
        }
        let mut cand = c.clone();
        cand.inputs[idx].p0 = 0;
        if emit(cand, visitor).is_break() { return ControlFlow::Break(()); }
    }
    ControlFlow::Continue(())
}

fn mutate_per(c: &PerCase, g: &mut Source) -> PerCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 {
        let i = g.int(0usize..m.inputs.len());
        m.inputs[i] = per_input(g);
    } else if m.inputs.len() < PER_MAX_INPUTS {
        m.inputs.push(per_input(g));
    }
    if !m.in_support() {
        m = c.clone();
    }
    m
}

/// Generator for the pty_open_exclusivity_and_inetd_reaccept_contract slice, shrinker/mutator attached.
pub fn per_gen() -> impl ephyra::Gen<Value = PerCase> {
    gen_per.with_shrink(shrink_per).with_mutate(mutate_per).boxed()
}

/// One-step shrink candidates for a case (A2-1089 regression helper).
pub fn per_shrink_candidates(c: &PerCase) -> Vec<PerCase> {
    let mut v = Vec::new();
    let _ = shrink_per(c, &mut |cand| {
        v.push(cand);
        ControlFlow::Continue(())
    });
    v
}

/// Upper bound on inputs per `MspCase` (ROCK-110).
pub const MSP_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MspInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl MspInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MspCase { pub inputs: Vec<MspInput> }
impl MspCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > MSP_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 2 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            let max = match i.kind { 0 => 5, 1 => 5, _ => 3 };
            if i.p0 > max { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn msp_witness_inputs() -> Vec<MspInput> {
    let mut v = Vec::new();
    for k in 0..3u8 { let max = if k < 2 { 5 } else { 3 }; for p0 in 0..=max { v.push(MspInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn msp_input(g: &mut Source) -> MspInput {
    let k = g.int(0u32..3) as u8; let max = if k < 2 { 5 } else { 3 };
    MspInput::new(k, g.int(0u32..=max), 0,0,0,0,0,0,0)
}
fn gen_msp(g: &mut Source) -> MspCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = msp_witness_inputs(); } else {
        let n = g.int(1u32..=MSP_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(msp_input(g)); }
    }
    inputs.truncate(MSP_MAX_INPUTS);
    let c = MspCase { inputs };
    if c.in_support() { c } else { MspCase { inputs: msp_witness_inputs() } }
}
fn shrink_msp(c: &MspCase, visitor: &mut dyn FnMut(MspCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: MspCase, visitor: &mut dyn FnMut(MspCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_msp(c: &MspCase, g: &mut Source) -> MspCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = msp_input(g); }
    else if m.inputs.len() < MSP_MAX_INPUTS { m.inputs.push(msp_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn msp_gen() -> impl ephyra::Gen<Value = MspCase> { gen_msp.with_shrink(shrink_msp).with_mutate(mutate_msp).boxed() }
pub fn msp_shrink_candidates(c: &MspCase) -> Vec<MspCase> { let mut v = Vec::new(); let _ = shrink_msp(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `AmxCase` (ROCK-111).
pub const AMX_MAX_INPUTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AmxInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl AmxInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AmxCase { pub inputs: Vec<AmxInput> }
impl AmxCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > AMX_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 2 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            let max = match i.kind { 0 => 5, 1 => 5, _ => 3 };
            if i.p0 > max { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn amx_witness_inputs() -> Vec<AmxInput> {
    let mut v = Vec::new();
    for k in 0..3u8 { let max = if k < 2 { 5 } else { 3 }; for p0 in 0..=max { v.push(AmxInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn amx_input(g: &mut Source) -> AmxInput {
    let k = g.int(0u32..3) as u8; let max = if k < 2 { 5 } else { 3 };
    AmxInput::new(k, g.int(0u32..=max), 0,0,0,0,0,0,0)
}
fn gen_amx(g: &mut Source) -> AmxCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = amx_witness_inputs(); } else {
        let n = g.int(1u32..=AMX_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(amx_input(g)); }
    }
    inputs.truncate(AMX_MAX_INPUTS);
    let c = AmxCase { inputs };
    if c.in_support() { c } else { AmxCase { inputs: amx_witness_inputs() } }
}
fn shrink_amx(c: &AmxCase, visitor: &mut dyn FnMut(AmxCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: AmxCase, visitor: &mut dyn FnMut(AmxCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_amx(c: &AmxCase, g: &mut Source) -> AmxCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = amx_input(g); }
    else if m.inputs.len() < AMX_MAX_INPUTS { m.inputs.push(amx_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn amx_gen() -> impl ephyra::Gen<Value = AmxCase> { gen_amx.with_shrink(shrink_amx).with_mutate(mutate_amx).boxed() }
pub fn amx_shrink_candidates(c: &AmxCase) -> Vec<AmxCase> { let mut v = Vec::new(); let _ = shrink_amx(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `WspCase` (ROCK-112, A2-1561).
pub const WSP_MAX_INPUTS: usize = 24;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WspInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl WspInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WspCase { pub inputs: Vec<WspInput> }
impl WspCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WSP_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn wsp_witness_inputs() -> Vec<WspInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(WspInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn wsp_input(g: &mut Source) -> WspInput {
    let k = g.int(0u32..4) as u8;
    WspInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0)
}
fn gen_wsp(g: &mut Source) -> WspCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wsp_witness_inputs(); } else {
        let n = g.int(1u32..=WSP_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wsp_input(g)); }
    }
    inputs.truncate(WSP_MAX_INPUTS);
    let c = WspCase { inputs };
    if c.in_support() { c } else { WspCase { inputs: wsp_witness_inputs() } }
}
fn shrink_wsp(c: &WspCase, visitor: &mut dyn FnMut(WspCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WspCase, visitor: &mut dyn FnMut(WspCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wsp(c: &WspCase, g: &mut Source) -> WspCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wsp_input(g); }
    else if m.inputs.len() < WSP_MAX_INPUTS { m.inputs.push(wsp_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wsp_gen() -> impl ephyra::Gen<Value = WspCase> { gen_wsp.with_shrink(shrink_wsp).with_mutate(mutate_wsp).boxed() }
pub fn wsp_shrink_candidates(c: &WspCase) -> Vec<WspCase> { let mut v = Vec::new(); let _ = shrink_wsp(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `WfbCase` (ROCK-113, A2-1561).
pub const WFB_MAX_INPUTS: usize = 24;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WfbInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl WfbInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WfbCase { pub inputs: Vec<WfbInput> }
impl WfbCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WFB_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn wfb_witness_inputs() -> Vec<WfbInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(WfbInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn wfb_input(g: &mut Source) -> WfbInput {
    let k = g.int(0u32..4) as u8;
    WfbInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0)
}
fn gen_wfb(g: &mut Source) -> WfbCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wfb_witness_inputs(); } else {
        let n = g.int(1u32..=WFB_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wfb_input(g)); }
    }
    inputs.truncate(WFB_MAX_INPUTS);
    let c = WfbCase { inputs };
    if c.in_support() { c } else { WfbCase { inputs: wfb_witness_inputs() } }
}
fn shrink_wfb(c: &WfbCase, visitor: &mut dyn FnMut(WfbCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WfbCase, visitor: &mut dyn FnMut(WfbCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wfb(c: &WfbCase, g: &mut Source) -> WfbCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wfb_input(g); }
    else if m.inputs.len() < WFB_MAX_INPUTS { m.inputs.push(wfb_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wfb_gen() -> impl ephyra::Gen<Value = WfbCase> { gen_wfb.with_shrink(shrink_wfb).with_mutate(mutate_wfb).boxed() }
pub fn wfb_shrink_candidates(c: &WfbCase) -> Vec<WfbCase> { let mut v = Vec::new(); let _ = shrink_wfb(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `WrtCase` (ROCK-114, A2-1570).
pub const WRT_MAX_INPUTS: usize = 26;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WrtInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl WrtInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WrtCase { pub inputs: Vec<WrtInput> }
impl WrtCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WRT_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 2 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            let max = match i.kind { 0 => 5, _ => 9 };
            if i.p0 > max { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn wrt_witness_inputs() -> Vec<WrtInput> {
    let mut v = Vec::new();
    for k in 0..3u8 { let max = if k == 0 { 5 } else { 9 }; for p0 in 0..=max { v.push(WrtInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn wrt_input(g: &mut Source) -> WrtInput {
    let k = g.int(0u32..3) as u8; let max = if k == 0 { 5 } else { 9 };
    WrtInput::new(k, g.int(0u32..=max), 0,0,0,0,0,0,0)
}
fn gen_wrt(g: &mut Source) -> WrtCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wrt_witness_inputs(); } else {
        let n = g.int(1u32..=WRT_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wrt_input(g)); }
    }
    inputs.truncate(WRT_MAX_INPUTS);
    let c = WrtCase { inputs };
    if c.in_support() { c } else { WrtCase { inputs: wrt_witness_inputs() } }
}
fn shrink_wrt(c: &WrtCase, visitor: &mut dyn FnMut(WrtCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WrtCase, visitor: &mut dyn FnMut(WrtCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wrt(c: &WrtCase, g: &mut Source) -> WrtCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wrt_input(g); }
    else if m.inputs.len() < WRT_MAX_INPUTS { m.inputs.push(wrt_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wrt_gen() -> impl ephyra::Gen<Value = WrtCase> { gen_wrt.with_shrink(shrink_wrt).with_mutate(mutate_wrt).boxed() }
pub fn wrt_shrink_candidates(c: &WrtCase) -> Vec<WrtCase> { let mut v = Vec::new(); let _ = shrink_wrt(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `MriCase` (ROCK-115, A2-1570).
pub const MRI_MAX_INPUTS: usize = 19;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MriInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl MriInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MriCase { pub inputs: Vec<MriInput> }
impl MriCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > MRI_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 2 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            let max = match i.kind { 0 => 7, 1 => 5, _ => 4 };
            if i.p0 > max { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn mri_witness_inputs() -> Vec<MriInput> {
    let mut v = Vec::new();
    for k in 0..3u8 { let max = match k { 0 => 7, 1 => 5, _ => 4 }; for p0 in 0..=max { v.push(MriInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn mri_input(g: &mut Source) -> MriInput {
    let k = g.int(0u32..3) as u8; let max = match k { 0 => 7, 1 => 5, _ => 4 };
    MriInput::new(k, g.int(0u32..=max), 0,0,0,0,0,0,0)
}
fn gen_mri(g: &mut Source) -> MriCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = mri_witness_inputs(); } else {
        let n = g.int(1u32..=MRI_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(mri_input(g)); }
    }
    inputs.truncate(MRI_MAX_INPUTS);
    let c = MriCase { inputs };
    if c.in_support() { c } else { MriCase { inputs: mri_witness_inputs() } }
}
fn shrink_mri(c: &MriCase, visitor: &mut dyn FnMut(MriCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: MriCase, visitor: &mut dyn FnMut(MriCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_mri(c: &MriCase, g: &mut Source) -> MriCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = mri_input(g); }
    else if m.inputs.len() < MRI_MAX_INPUTS { m.inputs.push(mri_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn mri_gen() -> impl ephyra::Gen<Value = MriCase> { gen_mri.with_shrink(shrink_mri).with_mutate(mutate_mri).boxed() }
pub fn mri_shrink_candidates(c: &MriCase) -> Vec<MriCase> { let mut v = Vec::new(); let _ = shrink_mri(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `WaoCase` (ROCK-116, A2-1576).
pub const WAO_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WaoInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl WaoInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WaoCase { pub inputs: Vec<WaoInput> }
impl WaoCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WAO_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn wao_witness_inputs() -> Vec<WaoInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(WaoInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn wao_input(g: &mut Source) -> WaoInput { let k = g.int(0u32..4) as u8; WaoInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_wao(g: &mut Source) -> WaoCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wao_witness_inputs(); } else {
        let n = g.int(1u32..=WAO_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wao_input(g)); }
    }
    inputs.truncate(WAO_MAX_INPUTS);
    let c = WaoCase { inputs };
    if c.in_support() { c } else { WaoCase { inputs: wao_witness_inputs() } }
}
fn shrink_wao(c: &WaoCase, visitor: &mut dyn FnMut(WaoCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WaoCase, visitor: &mut dyn FnMut(WaoCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wao(c: &WaoCase, g: &mut Source) -> WaoCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wao_input(g); }
    else if m.inputs.len() < WAO_MAX_INPUTS { m.inputs.push(wao_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wao_gen() -> impl ephyra::Gen<Value = WaoCase> { gen_wao.with_shrink(shrink_wao).with_mutate(mutate_wao).boxed() }
pub fn wao_shrink_candidates(c: &WaoCase) -> Vec<WaoCase> { let mut v = Vec::new(); let _ = shrink_wao(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `PncCase` (ROCK-117, A2-1576).
pub const PNC_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PncInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl PncInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PncCase { pub inputs: Vec<PncInput> }
impl PncCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > PNC_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn pnc_witness_inputs() -> Vec<PncInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(PncInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn pnc_input(g: &mut Source) -> PncInput { let k = g.int(0u32..4) as u8; PncInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_pnc(g: &mut Source) -> PncCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = pnc_witness_inputs(); } else {
        let n = g.int(1u32..=PNC_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(pnc_input(g)); }
    }
    inputs.truncate(PNC_MAX_INPUTS);
    let c = PncCase { inputs };
    if c.in_support() { c } else { PncCase { inputs: pnc_witness_inputs() } }
}
fn shrink_pnc(c: &PncCase, visitor: &mut dyn FnMut(PncCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: PncCase, visitor: &mut dyn FnMut(PncCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_pnc(c: &PncCase, g: &mut Source) -> PncCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = pnc_input(g); }
    else if m.inputs.len() < PNC_MAX_INPUTS { m.inputs.push(pnc_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn pnc_gen() -> impl ephyra::Gen<Value = PncCase> { gen_pnc.with_shrink(shrink_pnc).with_mutate(mutate_pnc).boxed() }
pub fn pnc_shrink_candidates(c: &PncCase) -> Vec<PncCase> { let mut v = Vec::new(); let _ = shrink_pnc(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `Am2Case` (ROCK-118, A2-1583).
pub const AM2_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Am2Input { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl Am2Input { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Am2Case { pub inputs: Vec<Am2Input> }
impl Am2Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > AM2_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn am2_witness_inputs() -> Vec<Am2Input> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(Am2Input::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn am2_input(g: &mut Source) -> Am2Input { let k = g.int(0u32..4) as u8; Am2Input::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_am2(g: &mut Source) -> Am2Case {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = am2_witness_inputs(); } else {
        let n = g.int(1u32..=AM2_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(am2_input(g)); }
    }
    inputs.truncate(AM2_MAX_INPUTS);
    let c = Am2Case { inputs };
    if c.in_support() { c } else { Am2Case { inputs: am2_witness_inputs() } }
}
fn shrink_am2(c: &Am2Case, visitor: &mut dyn FnMut(Am2Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: Am2Case, visitor: &mut dyn FnMut(Am2Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_am2(c: &Am2Case, g: &mut Source) -> Am2Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = am2_input(g); }
    else if m.inputs.len() < AM2_MAX_INPUTS { m.inputs.push(am2_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn am2_gen() -> impl ephyra::Gen<Value = Am2Case> { gen_am2.with_shrink(shrink_am2).with_mutate(mutate_am2).boxed() }
pub fn am2_shrink_candidates(c: &Am2Case) -> Vec<Am2Case> { let mut v = Vec::new(); let _ = shrink_am2(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `WrvCase` (ROCK-119, A2-1587).
pub const WRV_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WrvInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl WrvInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WrvCase { pub inputs: Vec<WrvInput> }
impl WrvCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WRV_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn wrv_witness_inputs() -> Vec<WrvInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(WrvInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn wrv_input(g: &mut Source) -> WrvInput { let k = g.int(0u32..4) as u8; WrvInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_wrv(g: &mut Source) -> WrvCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wrv_witness_inputs(); } else {
        let n = g.int(1u32..=WRV_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wrv_input(g)); }
    }
    inputs.truncate(WRV_MAX_INPUTS);
    let c = WrvCase { inputs };
    if c.in_support() { c } else { WrvCase { inputs: wrv_witness_inputs() } }
}
fn shrink_wrv(c: &WrvCase, visitor: &mut dyn FnMut(WrvCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WrvCase, visitor: &mut dyn FnMut(WrvCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wrv(c: &WrvCase, g: &mut Source) -> WrvCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wrv_input(g); }
    else if m.inputs.len() < WRV_MAX_INPUTS { m.inputs.push(wrv_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wrv_gen() -> impl ephyra::Gen<Value = WrvCase> { gen_wrv.with_shrink(shrink_wrv).with_mutate(mutate_wrv).boxed() }
pub fn wrv_shrink_candidates(c: &WrvCase) -> Vec<WrvCase> { let mut v = Vec::new(); let _ = shrink_wrv(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `WtwCase` (ROCK-120, A2-1594).
pub const WTW_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WtwInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl WtwInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WtwCase { pub inputs: Vec<WtwInput> }
impl WtwCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WTW_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn wtw_witness_inputs() -> Vec<WtwInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(WtwInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn wtw_input(g: &mut Source) -> WtwInput { let k = g.int(0u32..4) as u8; WtwInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_wtw(g: &mut Source) -> WtwCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wtw_witness_inputs(); } else {
        let n = g.int(1u32..=WTW_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wtw_input(g)); }
    }
    inputs.truncate(WTW_MAX_INPUTS);
    let c = WtwCase { inputs };
    if c.in_support() { c } else { WtwCase { inputs: wtw_witness_inputs() } }
}
fn shrink_wtw(c: &WtwCase, visitor: &mut dyn FnMut(WtwCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WtwCase, visitor: &mut dyn FnMut(WtwCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wtw(c: &WtwCase, g: &mut Source) -> WtwCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wtw_input(g); }
    else if m.inputs.len() < WTW_MAX_INPUTS { m.inputs.push(wtw_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wtw_gen() -> impl ephyra::Gen<Value = WtwCase> { gen_wtw.with_shrink(shrink_wtw).with_mutate(mutate_wtw).boxed() }
pub fn wtw_shrink_candidates(c: &WtwCase) -> Vec<WtwCase> { let mut v = Vec::new(); let _ = shrink_wtw(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `WpsCase` (ROCK-121, A2-1599).
pub const WPS_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WpsInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl WpsInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WpsCase { pub inputs: Vec<WpsInput> }
impl WpsCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WPS_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn wps_witness_inputs() -> Vec<WpsInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(WpsInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn wps_input(g: &mut Source) -> WpsInput { let k = g.int(0u32..4) as u8; WpsInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_wps(g: &mut Source) -> WpsCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wps_witness_inputs(); } else {
        let n = g.int(1u32..=WPS_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wps_input(g)); }
    }
    inputs.truncate(WPS_MAX_INPUTS);
    let c = WpsCase { inputs };
    if c.in_support() { c } else { WpsCase { inputs: wps_witness_inputs() } }
}
fn shrink_wps(c: &WpsCase, visitor: &mut dyn FnMut(WpsCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WpsCase, visitor: &mut dyn FnMut(WpsCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wps(c: &WpsCase, g: &mut Source) -> WpsCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wps_input(g); }
    else if m.inputs.len() < WPS_MAX_INPUTS { m.inputs.push(wps_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wps_gen() -> impl ephyra::Gen<Value = WpsCase> { gen_wps.with_shrink(shrink_wps).with_mutate(mutate_wps).boxed() }
pub fn wps_shrink_candidates(c: &WpsCase) -> Vec<WpsCase> { let mut v = Vec::new(); let _ = shrink_wps(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `WmxCase` (ROCK-122, A2-1603).
pub const WMX_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WmxInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl WmxInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WmxCase { pub inputs: Vec<WmxInput> }
impl WmxCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WMX_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn wmx_witness_inputs() -> Vec<WmxInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(WmxInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn wmx_input(g: &mut Source) -> WmxInput { let k = g.int(0u32..4) as u8; WmxInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_wmx(g: &mut Source) -> WmxCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wmx_witness_inputs(); } else {
        let n = g.int(1u32..=WMX_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wmx_input(g)); }
    }
    inputs.truncate(WMX_MAX_INPUTS);
    let c = WmxCase { inputs };
    if c.in_support() { c } else { WmxCase { inputs: wmx_witness_inputs() } }
}
fn shrink_wmx(c: &WmxCase, visitor: &mut dyn FnMut(WmxCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WmxCase, visitor: &mut dyn FnMut(WmxCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wmx(c: &WmxCase, g: &mut Source) -> WmxCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wmx_input(g); }
    else if m.inputs.len() < WMX_MAX_INPUTS { m.inputs.push(wmx_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wmx_gen() -> impl ephyra::Gen<Value = WmxCase> { gen_wmx.with_shrink(shrink_wmx).with_mutate(mutate_wmx).boxed() }
pub fn wmx_shrink_candidates(c: &WmxCase) -> Vec<WmxCase> { let mut v = Vec::new(); let _ = shrink_wmx(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `Am4Case` (ROCK-123, A2-1605).
pub const AM4_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Am4Input { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl Am4Input { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Am4Case { pub inputs: Vec<Am4Input> }
impl Am4Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > AM4_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn am4_witness_inputs() -> Vec<Am4Input> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(Am4Input::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn am4_input(g: &mut Source) -> Am4Input { let k = g.int(0u32..4) as u8; Am4Input::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_am4(g: &mut Source) -> Am4Case {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = am4_witness_inputs(); } else {
        let n = g.int(1u32..=AM4_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(am4_input(g)); }
    }
    inputs.truncate(AM4_MAX_INPUTS);
    let c = Am4Case { inputs };
    if c.in_support() { c } else { Am4Case { inputs: am4_witness_inputs() } }
}
fn shrink_am4(c: &Am4Case, visitor: &mut dyn FnMut(Am4Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: Am4Case, visitor: &mut dyn FnMut(Am4Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_am4(c: &Am4Case, g: &mut Source) -> Am4Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = am4_input(g); }
    else if m.inputs.len() < AM4_MAX_INPUTS { m.inputs.push(am4_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn am4_gen() -> impl ephyra::Gen<Value = Am4Case> { gen_am4.with_shrink(shrink_am4).with_mutate(mutate_am4).boxed() }
pub fn am4_shrink_candidates(c: &Am4Case) -> Vec<Am4Case> { let mut v = Vec::new(); let _ = shrink_am4(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `WxrCase` (ROCK-124, A2-1609).
pub const WXR_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WxrInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl WxrInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WxrCase { pub inputs: Vec<WxrInput> }
impl WxrCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WXR_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn wxr_witness_inputs() -> Vec<WxrInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(WxrInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn wxr_input(g: &mut Source) -> WxrInput { let k = g.int(0u32..4) as u8; WxrInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_wxr(g: &mut Source) -> WxrCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wxr_witness_inputs(); } else {
        let n = g.int(1u32..=WXR_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wxr_input(g)); }
    }
    inputs.truncate(WXR_MAX_INPUTS);
    let c = WxrCase { inputs };
    if c.in_support() { c } else { WxrCase { inputs: wxr_witness_inputs() } }
}
fn shrink_wxr(c: &WxrCase, visitor: &mut dyn FnMut(WxrCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WxrCase, visitor: &mut dyn FnMut(WxrCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wxr(c: &WxrCase, g: &mut Source) -> WxrCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wxr_input(g); }
    else if m.inputs.len() < WXR_MAX_INPUTS { m.inputs.push(wxr_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wxr_gen() -> impl ephyra::Gen<Value = WxrCase> { gen_wxr.with_shrink(shrink_wxr).with_mutate(mutate_wxr).boxed() }
pub fn wxr_shrink_candidates(c: &WxrCase) -> Vec<WxrCase> { let mut v = Vec::new(); let _ = shrink_wxr(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// Upper bound on inputs per `Am5Case` (ROCK-125, A2-1609).
pub const AM5_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Am5Input { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl Am5Input { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Am5Case { pub inputs: Vec<Am5Input> }
impl Am5Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > AM5_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn am5_witness_inputs() -> Vec<Am5Input> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(Am5Input::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn am5_input(g: &mut Source) -> Am5Input { let k = g.int(0u32..4) as u8; Am5Input::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_am5(g: &mut Source) -> Am5Case {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = am5_witness_inputs(); } else {
        let n = g.int(1u32..=AM5_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(am5_input(g)); }
    }
    inputs.truncate(AM5_MAX_INPUTS);
    let c = Am5Case { inputs };
    if c.in_support() { c } else { Am5Case { inputs: am5_witness_inputs() } }
}
fn shrink_am5(c: &Am5Case, visitor: &mut dyn FnMut(Am5Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: Am5Case, visitor: &mut dyn FnMut(Am5Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_am5(c: &Am5Case, g: &mut Source) -> Am5Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = am5_input(g); }
    else if m.inputs.len() < AM5_MAX_INPUTS { m.inputs.push(am5_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn am5_gen() -> impl ephyra::Gen<Value = Am5Case> { gen_am5.with_shrink(shrink_am5).with_mutate(mutate_am5).boxed() }
pub fn am5_shrink_candidates(c: &Am5Case) -> Vec<Am5Case> { let mut v = Vec::new(); let _ = shrink_am5(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-126 (A2-1615) PIC case.
pub const PIC_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PicInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl PicInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PicCase { pub inputs: Vec<PicInput> }
impl PicCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > PIC_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn pic_witness_inputs() -> Vec<PicInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(PicInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn pic_input(g: &mut Source) -> PicInput { let k = g.int(0u32..4) as u8; PicInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_pic(g: &mut Source) -> PicCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = pic_witness_inputs(); } else {
        let n = g.int(1u32..=PIC_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(pic_input(g)); }
    }
    inputs.truncate(PIC_MAX_INPUTS);
    let c = PicCase { inputs };
    if c.in_support() { c } else { PicCase { inputs: pic_witness_inputs() } }
}
fn shrink_pic(c: &PicCase, visitor: &mut dyn FnMut(PicCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: PicCase, visitor: &mut dyn FnMut(PicCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_pic(c: &PicCase, g: &mut Source) -> PicCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = pic_input(g); }
    else if m.inputs.len() < PIC_MAX_INPUTS { m.inputs.push(pic_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn pic_gen() -> impl ephyra::Gen<Value = PicCase> { gen_pic.with_shrink(shrink_pic).with_mutate(mutate_pic).boxed() }
pub fn pic_shrink_candidates(c: &PicCase) -> Vec<PicCase> { let mut v = Vec::new(); let _ = shrink_pic(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-127 (A2-1615) RLE case.
pub const RLE_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct RleInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl RleInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct RleCase { pub inputs: Vec<RleInput> }
impl RleCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > RLE_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn rle_witness_inputs() -> Vec<RleInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(RleInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn rle_input(g: &mut Source) -> RleInput { let k = g.int(0u32..4) as u8; RleInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_rle(g: &mut Source) -> RleCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = rle_witness_inputs(); } else {
        let n = g.int(1u32..=RLE_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(rle_input(g)); }
    }
    inputs.truncate(RLE_MAX_INPUTS);
    let c = RleCase { inputs };
    if c.in_support() { c } else { RleCase { inputs: rle_witness_inputs() } }
}
fn shrink_rle(c: &RleCase, visitor: &mut dyn FnMut(RleCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: RleCase, visitor: &mut dyn FnMut(RleCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_rle(c: &RleCase, g: &mut Source) -> RleCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = rle_input(g); }
    else if m.inputs.len() < RLE_MAX_INPUTS { m.inputs.push(rle_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn rle_gen() -> impl ephyra::Gen<Value = RleCase> { gen_rle.with_shrink(shrink_rle).with_mutate(mutate_rle).boxed() }
pub fn rle_shrink_candidates(c: &RleCase) -> Vec<RleCase> { let mut v = Vec::new(); let _ = shrink_rle(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }
/// ROCK-128 (A2-1620) mrs case.
pub const MRS_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MRSInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl MRSInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MRSCase { pub inputs: Vec<MRSInput> }
impl MRSCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > MRS_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn mrs_witness_inputs() -> Vec<MRSInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(MRSInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn mrs_input(g: &mut Source) -> MRSInput { let k = g.int(0u32..4) as u8; MRSInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_mrs(g: &mut Source) -> MRSCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = mrs_witness_inputs(); } else {
        let n = g.int(1u32..=MRS_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(mrs_input(g)); }
    }
    inputs.truncate(MRS_MAX_INPUTS);
    let c = MRSCase { inputs };
    if c.in_support() { c } else { MRSCase { inputs: mrs_witness_inputs() } }
}
fn shrink_mrs(c: &MRSCase, visitor: &mut dyn FnMut(MRSCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: MRSCase, visitor: &mut dyn FnMut(MRSCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_mrs(c: &MRSCase, g: &mut Source) -> MRSCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = mrs_input(g); }
    else if m.inputs.len() < MRS_MAX_INPUTS { m.inputs.push(mrs_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn mrs_gen() -> impl ephyra::Gen<Value = MRSCase> { gen_mrs.with_shrink(shrink_mrs).with_mutate(mutate_mrs).boxed() }
pub fn mrs_shrink_candidates(c: &MRSCase) -> Vec<MRSCase> { let mut v = Vec::new(); let _ = shrink_mrs(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-129 (A2-1620) mst case.
pub const MST_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MSTInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl MSTInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MSTCase { pub inputs: Vec<MSTInput> }
impl MSTCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > MST_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn mst_witness_inputs() -> Vec<MSTInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(MSTInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn mst_input(g: &mut Source) -> MSTInput { let k = g.int(0u32..4) as u8; MSTInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_mst(g: &mut Source) -> MSTCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = mst_witness_inputs(); } else {
        let n = g.int(1u32..=MST_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(mst_input(g)); }
    }
    inputs.truncate(MST_MAX_INPUTS);
    let c = MSTCase { inputs };
    if c.in_support() { c } else { MSTCase { inputs: mst_witness_inputs() } }
}
fn shrink_mst(c: &MSTCase, visitor: &mut dyn FnMut(MSTCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: MSTCase, visitor: &mut dyn FnMut(MSTCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_mst(c: &MSTCase, g: &mut Source) -> MSTCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = mst_input(g); }
    else if m.inputs.len() < MST_MAX_INPUTS { m.inputs.push(mst_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn mst_gen() -> impl ephyra::Gen<Value = MSTCase> { gen_mst.with_shrink(shrink_mst).with_mutate(mutate_mst).boxed() }
pub fn mst_shrink_candidates(c: &MSTCase) -> Vec<MSTCase> { let mut v = Vec::new(); let _ = shrink_mst(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-130 (A2-1628) urp case.
pub const URP_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct URPInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl URPInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct URPCase { pub inputs: Vec<URPInput> }
impl URPCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > URP_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn urp_witness_inputs() -> Vec<URPInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(URPInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn urp_input(g: &mut Source) -> URPInput { let k = g.int(0u32..4) as u8; URPInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_urp(g: &mut Source) -> URPCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = urp_witness_inputs(); } else {
        let n = g.int(1u32..=URP_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(urp_input(g)); }
    }
    inputs.truncate(URP_MAX_INPUTS);
    let c = URPCase { inputs };
    if c.in_support() { c } else { URPCase { inputs: urp_witness_inputs() } }
}
fn shrink_urp(c: &URPCase, visitor: &mut dyn FnMut(URPCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: URPCase, visitor: &mut dyn FnMut(URPCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_urp(c: &URPCase, g: &mut Source) -> URPCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = urp_input(g); }
    else if m.inputs.len() < URP_MAX_INPUTS { m.inputs.push(urp_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn urp_gen() -> impl ephyra::Gen<Value = URPCase> { gen_urp.with_shrink(shrink_urp).with_mutate(mutate_urp).boxed() }
pub fn urp_shrink_candidates(c: &URPCase) -> Vec<URPCase> { let mut v = Vec::new(); let _ = shrink_urp(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-131 (A2-1628) pnc case.
pub const NIC_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct NicInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32, pub p6: u32, pub p7: u32 }
impl NicInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5, p6, p7 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct NicCase { pub inputs: Vec<NicInput> }
impl NicCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > NIC_MAX_INPUTS { return false; }
        for i in &self.inputs {
            if i.kind > 3 || [i.p1,i.p2,i.p3,i.p4,i.p5,i.p6,i.p7].iter().any(|v| *v != 0) { return false; }
            if i.p0 > 5 { return false; }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + (i.p0 > 0) as u64 + i.p0 as u64).sum::<u64>() }
}
pub fn nic_witness_inputs() -> Vec<NicInput> {
    let mut v = Vec::new();
    for k in 0..4u8 { for p0 in 0..=5u32 { v.push(NicInput::new(k, p0, 0,0,0,0,0,0,0)); } }
    v
}
fn nic_input(g: &mut Source) -> NicInput { let k = g.int(0u32..4) as u8; NicInput::new(k, g.int(0u32..=5), 0,0,0,0,0,0,0) }
fn gen_nic(g: &mut Source) -> NicCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = nic_witness_inputs(); } else {
        let n = g.int(1u32..=NIC_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(nic_input(g)); }
    }
    inputs.truncate(NIC_MAX_INPUTS);
    let c = NicCase { inputs };
    if c.in_support() { c } else { NicCase { inputs: nic_witness_inputs() } }
}
fn shrink_nic(c: &NicCase, visitor: &mut dyn FnMut(NicCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: NicCase, visitor: &mut dyn FnMut(NicCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_nic(c: &NicCase, g: &mut Source) -> NicCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = nic_input(g); }
    else if m.inputs.len() < NIC_MAX_INPUTS { m.inputs.push(nic_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn nic_gen() -> impl ephyra::Gen<Value = NicCase> { gen_nic.with_shrink(shrink_nic).with_mutate(mutate_nic).boxed() }
pub fn nic_shrink_candidates(c: &NicCase) -> Vec<NicCase> { let mut v = Vec::new(); let _ = shrink_nic(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-132 (A2-1648) tzn case: the A2-1637 timezone stack.
pub const TZN_MAX_INPUTS: usize = 40;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TzInput { pub kind: u8, pub p0: u32, pub p1: u32 }
impl TzInput { fn new(kind: u8, p0: u32, p1: u32) -> Self { Self { kind, p0, p1 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TzCase { pub inputs: Vec<TzInput> }
impl TzCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > TZN_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 | 1 | 2 => { if i.p0 > 17 || i.p1 > 18 { return false; } }
                3 => { if i.p0 > 17 { return false; } }
                4 => { if i.p0 > 7 || i.p1 > 18 { return false; } }
                5 => { if i.p0 > 7 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
/// One witness input per parser/boundary/loading/consumer behavior the
/// 48 mutations flip; see `src/timezone_consumers.rs`.
pub fn tzn_witness_inputs() -> Vec<TzInput> {
    vec![
        TzInput::new(0, 2, 5),    // EST5EDT in January: POSIX sign, northern rules
        TzInput::new(0, 15, 5),   // bare +02:00: intuitive sign
        TzInput::new(0, 7, 3),    // J60 in a leap year: the leap skip
        TzInput::new(0, 2, 9),    // US default rules vs M4.1.0
        TzInput::new(0, 2, 6),    // the /time default (00:30 local on switch day)
        TzInput::new(0, 2, 10),   // mid-DST: the dst offset default
        TzInput::new(0, 6, 5),    // AEST southern hemisphere in January
        TzInput::new(0, 2, 12),   // the US end transition (DST vs std offset)
        TzInput::new(0, 17, 13),  // NZ week 5 = last
        TzInput::new(2, 0, 1),    // negative epoch: floor_div
        TzInput::new(2, 0, 0),    // wday
        TzInput::new(2, 0, 3),    // leap year February
        TzInput::new(2, 0, 18),   // non-leap February -> March
        TzInput::new(3, 14, 0),   // two-letter name rejected
        TzInput::new(3, 12, 0),   // hours > 24 rejected
        TzInput::new(3, 13, 0),   // minutes > 59 rejected
        TzInput::new(3, 8, 0),    // Jn out of range rejected
        TzInput::new(3, 10, 0),   // week out of range rejected
        TzInput::new(3, 11, 0),   // dow out of range rejected
        TzInput::new(4, 0, 9),    // $TZ wins over /etc/timezone
        TzInput::new(4, 2, 9),    // invalid $TZ falls through to the file
        TzInput::new(4, 6, 9),    // the file's newline cut
        TzInput::new(4, 7, 9),    // invalid file: FROM_BAD
        TzInput::new(5, 0, 0),    // date wiring
        TzInput::new(5, 1, 0),    // tzset wiring
        TzInput::new(5, 2, 0),    // lsx wiring
        TzInput::new(5, 3, 0),    // w/who wiring
        TzInput::new(5, 4, 0),    // logger wiring
        TzInput::new(5, 5, 0),    // crond wiring
        TzInput::new(5, 6, 0),    // syslogd wiring
        TzInput::new(5, 7, 0),    // rc.conf wiring
    ]
}
fn tzn_input(g: &mut Source) -> TzInput {
    let k = g.int(0u32..6) as u8;
    match k {
        0 | 1 | 2 => TzInput::new(k, g.int(0u32..=17), g.int(0u32..=18)),
        3 => TzInput::new(k, g.int(0u32..=17), 0),
        4 => TzInput::new(k, g.int(0u32..=7), g.int(0u32..=18)),
        _ => TzInput::new(k, g.int(0u32..=7), 0),
    }
}
fn gen_tzn(g: &mut Source) -> TzCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = tzn_witness_inputs(); } else {
        let n = g.int(1u32..=TZN_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(tzn_input(g)); }
    }
    inputs.truncate(TZN_MAX_INPUTS);
    let c = TzCase { inputs };
    if c.in_support() { c } else { TzCase { inputs: tzn_witness_inputs() } }
}
fn shrink_tzn(c: &TzCase, visitor: &mut dyn FnMut(TzCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: TzCase, visitor: &mut dyn FnMut(TzCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_tzn(c: &TzCase, g: &mut Source) -> TzCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = tzn_input(g); }
    else if m.inputs.len() < TZN_MAX_INPUTS { m.inputs.push(tzn_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn tzn_gen() -> impl ephyra::Gen<Value = TzCase> { gen_tzn.with_shrink(shrink_tzn).with_mutate(mutate_tzn).boxed() }
pub fn tzn_shrink_candidates(c: &TzCase) -> Vec<TzCase> { let mut v = Vec::new(); let _ = shrink_tzn(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-133 (A2-1648) hsm case: the A2-1631 hotspot map + offload plan.
pub const HSM_MAX_INPUTS: usize = 24;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HsmInput { pub kind: u8, pub p0: u32, pub p1: u32 }
impl HsmInput { fn new(kind: u8, p0: u32, p1: u32) -> Self { Self { kind, p0, p1 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HsmCase { pub inputs: Vec<HsmInput> }
impl HsmCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > HSM_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 14 || i.p1 != 0 { return false; } }
                1 => { if i.p0 > 1 || i.p1 > 4 { return false; } }
                2 => { if i.p0 != 0 || i.p1 != 0 { return false; } }
                3 => { if i.p0 > 1 || i.p1 != 0 { return false; } }
                4 => { if i.p0 > 4 || i.p1 != 0 { return false; } }
                5 => { if i.p0 > 5 || i.p1 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
/// One witness per ranking/doc/json invariant the 25 mutations flip.
pub fn hsm_witness_inputs() -> Vec<HsmInput> {
    vec![
        HsmInput::new(0, 0, 0),   // the top15 sort key
        HsmInput::new(0, 8, 0),   // the leading-underscore profile lookup
        HsmInput::new(0, 14, 0),  // the 15-entry cap
        HsmInput::new(1, 0, 0),   // the cycles-first offload order
        HsmInput::new(1, 0, 1),   // OFFLOAD_CATEGORIES membership
        HsmInput::new(1, 0, 4),   // rank top = 5
        HsmInput::new(1, 1, 4),   // LIBMAUX_CATEGORIES membership
        HsmInput::new(2, 0, 0),   // lc.main:copy value + percent
        HsmInput::new(3, 0, 0),   // A2FPGA break-even formula
        HsmInput::new(3, 1, 0),   // WPU break-even formula
        HsmInput::new(4, 0, 0),   // the target assignment as one check
        HsmInput::new(4, 2, 0),   // Phase 2 target
        HsmInput::new(4, 3, 0),   // Phase 3 target
        HsmInput::new(4, 4, 0),   // Phase 4 target
        HsmInput::new(5, 0, 0),   // schema
        HsmInput::new(5, 1, 0),   // binary count
        HsmInput::new(5, 2, 0),   // category totals
        HsmInput::new(5, 3, 0),   // profile cycles identity
        HsmInput::new(5, 4, 0),   // top15 monotonicity
        HsmInput::new(5, 5, 0),   // below-break-even list
    ]
}
fn hsm_input(g: &mut Source) -> HsmInput {
    let k = g.int(0u32..6) as u8;
    match k {
        0 => HsmInput::new(k, g.int(0u32..=14), 0),
        1 => HsmInput::new(k, g.int(0u32..=1), g.int(0u32..=4)),
        3 => HsmInput::new(k, g.int(0u32..=1), 0),
        4 => HsmInput::new(k, g.int(0u32..=4), 0),
        5 => HsmInput::new(k, g.int(0u32..=5), 0),
        _ => HsmInput::new(k, 0, 0),
    }
}
fn gen_hsm(g: &mut Source) -> HsmCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = hsm_witness_inputs(); } else {
        let n = g.int(1u32..=HSM_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(hsm_input(g)); }
    }
    inputs.truncate(HSM_MAX_INPUTS);
    let c = HsmCase { inputs };
    if c.in_support() { c } else { HsmCase { inputs: hsm_witness_inputs() } }
}
fn shrink_hsm(c: &HsmCase, visitor: &mut dyn FnMut(HsmCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: HsmCase, visitor: &mut dyn FnMut(HsmCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_hsm(c: &HsmCase, g: &mut Source) -> HsmCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = hsm_input(g); }
    else if m.inputs.len() < HSM_MAX_INPUTS { m.inputs.push(hsm_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn hsm_gen() -> impl ephyra::Gen<Value = HsmCase> { gen_hsm.with_shrink(shrink_hsm).with_mutate(mutate_hsm).boxed() }
pub fn hsm_shrink_candidates(c: &HsmCase) -> Vec<HsmCase> { let mut v = Vec::new(); let _ = shrink_hsm(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-134 (A2-1655) tsw case: `/bin/time` + the offload switch.
pub const TSW_MAX_INPUTS: usize = 48;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TsInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32, pub p4: u32, pub p5: u32 }
impl TsInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32) -> Self { Self { kind, p0, p1, p2, p3, p4, p5 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TsCase { pub inputs: Vec<TsInput> }
impl TsCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > TSW_MAX_INPUTS { return false; }
        for i in &self.inputs {
            let zero_tail = |i: &TsInput, from: usize| {
                let vals = [i.p0, i.p1, i.p2, i.p3, i.p4, i.p5];
                vals[from..].iter().all(|v| *v == 0)
            };
            match i.kind {
                0 => { if i.p0 > 7 || !zero_tail(i, 1) { return false; } }
                1 => { if i.p0 > 7 || !zero_tail(i, 1) { return false; } }
                2 => { if i.p0 > 7 || i.p1 > 7 || i.p2 > 7 || i.p3 > 1 || i.p4 > 4 || i.p5 != 0 { return false; } }
                3 => { if i.p0 > 14 || !zero_tail(i, 1) { return false; } }
                4 => { if i.p0 > 7 || !zero_tail(i, 1) { return false; } }
                5 => { if i.p0 > 3 || !zero_tail(i, 1) { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn tsw_witness_inputs() -> Vec<TsInput> {
    let mut v = Vec::new();
    for p0 in 0..8u32 { v.push(TsInput::new(0, p0, 0, 0, 0, 0, 0)); }
    for p0 in 0..8u32 { v.push(TsInput::new(1, p0, 0, 0, 0, 0, 0)); }
    v.push(TsInput::new(2, 0, 1, 2, 1, 0, 0));
    v.push(TsInput::new(2, 0, 1, 2, 0, 0, 0));
    v.push(TsInput::new(2, 1, 2, 3, 1, 1, 0));
    v.push(TsInput::new(2, 3, 4, 5, 1, 2, 0));
    v.push(TsInput::new(2, 0, 0, 0, 0, 4, 0));
    for p0 in 0..15u32 { v.push(TsInput::new(3, p0, 0, 0, 0, 0, 0)); }
    for p0 in 0..8u32 { v.push(TsInput::new(4, p0, 0, 0, 0, 0, 0)); }
    for p0 in 0..4u32 { v.push(TsInput::new(5, p0, 0, 0, 0, 0, 0)); }
    v
}
fn tsw_input(g: &mut Source) -> TsInput {
    let k = g.int(0u32..6) as u8;
    match k {
        0 | 1 => TsInput::new(k, g.int(0u32..=7), 0, 0, 0, 0, 0),
        2 => TsInput::new(k, g.int(0u32..=7), g.int(0u32..=7), g.int(0u32..=7), g.int(0u32..=1), g.int(0u32..=4), 0),
        3 => TsInput::new(k, g.int(0u32..=14), 0, 0, 0, 0, 0),
        4 => TsInput::new(k, g.int(0u32..=7), 0, 0, 0, 0, 0),
        _ => TsInput::new(k, g.int(0u32..=3), 0, 0, 0, 0, 0),
    }
}
fn gen_tsw(g: &mut Source) -> TsCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = tsw_witness_inputs(); } else {
        let n = g.int(1u32..=TSW_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(tsw_input(g)); }
    }
    inputs.truncate(TSW_MAX_INPUTS);
    let c = TsCase { inputs };
    if c.in_support() { c } else { TsCase { inputs: tsw_witness_inputs() } }
}
fn shrink_tsw(c: &TsCase, visitor: &mut dyn FnMut(TsCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: TsCase, visitor: &mut dyn FnMut(TsCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_tsw(c: &TsCase, g: &mut Source) -> TsCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = tsw_input(g); }
    else if m.inputs.len() < TSW_MAX_INPUTS { m.inputs.push(tsw_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn tsw_gen() -> impl ephyra::Gen<Value = TsCase> { gen_tsw.with_shrink(shrink_tsw).with_mutate(mutate_tsw).boxed() }
pub fn tsw_shrink_candidates(c: &TsCase) -> Vec<TsCase> { let mut v = Vec::new(); let _ = shrink_tsw(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-135 (A2-1655) wsv case: the WPU MMIO window + streaming services.
pub const WSV_MAX_INPUTS: usize = 56;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WsvInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl WsvInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WsvCase { pub inputs: Vec<WsvInput> }
impl WsvCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WSV_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 12 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 3 || i.p1 > 2 || i.p2 > 1 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 5 || i.p1 > 6 || i.p2 > 5 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 5 || i.p1 > 4 || i.p2 > 5 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 5 || i.p1 > 2 || i.p2 > 5 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 5 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn wsv_witness_inputs() -> Vec<WsvInput> {
    let mut v = Vec::new();
    for p0 in 0..13u32 { v.push(WsvInput::new(0, p0, 0, 0, 0)); }
    for (p0, p1) in [(1u32, 0u32), (2, 0), (2, 1), (3, 0)] { v.push(WsvInput::new(1, p0, p1, 0, 0)); }
    for (p0, p1, p2) in [(0u32, 0u32, 0u32), (1, 1, 0), (2, 1, 0), (2, 4, 0), (3, 1, 0), (3, 2, 1), (4, 1, 0), (5, 1, 0), (2, 6, 0), (0, 1, 5)] {
        v.push(WsvInput::new(2, p0, p1, p2, 0));
    }
    for (p0, p1, p2) in [(2u32, 1u32, 0u32), (3, 2, 0), (2, 3, 1), (4, 1, 0), (2, 1, 5), (3, 1, 5), (4, 4, 0)] {
        v.push(WsvInput::new(3, p0, p1, p2, 0));
    }
    for (p0, p1, p2) in [(2u32, 0u32, 0u32), (2, 1, 0), (2, 2, 0), (2, 0, 2), (4, 0, 0), (4, 2, 0), (2, 0, 5)] {
        v.push(WsvInput::new(4, p0, p1, p2, 0));
    }
    for p0 in 0..6u32 { v.push(WsvInput::new(5, p0, 0, 0, 0)); }
    for (p0, p1) in [(0u32, 1u32), (1, 1), (2, 1)] { v.push(WsvInput::new(5, p0, p1, 0, 0)); }
    for p0 in 0..3u32 { v.push(WsvInput::new(6, p0, 0, 0, 0)); }
    v
}
fn wsv_input(g: &mut Source) -> WsvInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => WsvInput::new(k, g.int(0u32..=11), 0, 0, 0),
        1 => WsvInput::new(k, g.int(0u32..=3), g.int(0u32..=2), g.int(0u32..=1), 0),
        2 => WsvInput::new(k, g.int(0u32..=5), g.int(0u32..=5), g.int(0u32..=5), 0),
        3 => WsvInput::new(k, g.int(0u32..=5), g.int(0u32..=4), g.int(0u32..=5), 0),
        4 => WsvInput::new(k, g.int(0u32..=5), g.int(0u32..=2), g.int(0u32..=5), 0),
        5 => WsvInput::new(k, g.int(0u32..=5), g.int(0u32..=1), 0, 0),
        _ => WsvInput::new(k, g.int(0u32..=2), 0, 0, 0),
    }
}
fn gen_wsv(g: &mut Source) -> WsvCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wsv_witness_inputs(); } else {
        let n = g.int(1u32..=WSV_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wsv_input(g)); }
    }
    inputs.truncate(WSV_MAX_INPUTS);
    let c = WsvCase { inputs };
    if c.in_support() { c } else { WsvCase { inputs: wsv_witness_inputs() } }
}
fn shrink_wsv(c: &WsvCase, visitor: &mut dyn FnMut(WsvCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WsvCase, visitor: &mut dyn FnMut(WsvCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wsv(c: &WsvCase, g: &mut Source) -> WsvCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wsv_input(g); }
    else if m.inputs.len() < WSV_MAX_INPUTS { m.inputs.push(wsv_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wsv_gen() -> impl ephyra::Gen<Value = WsvCase> { gen_wsv.with_shrink(shrink_wsv).with_mutate(mutate_wsv).boxed() }
pub fn wsv_shrink_candidates(c: &WsvCase) -> Vec<WsvCase> { let mut v = Vec::new(); let _ = shrink_wsv(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-137 (A2-1669) uov case: the UOV verify client + CLI.
pub const UV_MAX_INPUTS: usize = 40;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct UvInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32 }
impl UvInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32) -> Self { Self { kind, p0, p1, p2 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct UvCase { pub inputs: Vec<UvInput> }
impl UvCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > UV_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 16 || i.p1 != 0 || i.p2 != 0 { return false; } }
                1 => { if i.p0 > 18 || i.p1 != 0 || i.p2 != 0 { return false; } }
                2 => { if i.p0 > 1 || i.p1 != 0 || i.p2 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64).sum::<u64>() }
}
pub fn uv_witness_inputs() -> Vec<UvInput> {
    let mut v = Vec::new();
    for p0 in 0..17u32 { v.push(UvInput::new(0, p0, 0, 0)); }
    for p0 in 0..19u32 { v.push(UvInput::new(1, p0, 0, 0)); }
    for p0 in 0..2u32 { v.push(UvInput::new(2, p0, 0, 0)); }
    v
}
fn uv_input(g: &mut Source) -> UvInput {
    let k = g.int(0u32..3) as u8;
    match k {
        0 => UvInput::new(k, g.int(0u32..=16), 0, 0),
        1 => UvInput::new(k, g.int(0u32..=18), 0, 0),
        _ => UvInput::new(k, g.int(0u32..=1), 0, 0),
    }
}
fn gen_uv(g: &mut Source) -> UvCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = uv_witness_inputs(); } else {
        let n = g.int(1u32..=UV_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(uv_input(g)); }
    }
    inputs.truncate(UV_MAX_INPUTS);
    let c = UvCase { inputs };
    if c.in_support() { c } else { UvCase { inputs: uv_witness_inputs() } }
}
fn shrink_uv(c: &UvCase, visitor: &mut dyn FnMut(UvCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: UvCase, visitor: &mut dyn FnMut(UvCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_uv(c: &UvCase, g: &mut Source) -> UvCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = uv_input(g); }
    else if m.inputs.len() < UV_MAX_INPUTS { m.inputs.push(uv_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn uv_gen() -> impl ephyra::Gen<Value = UvCase> { gen_uv.with_shrink(shrink_uv).with_mutate(mutate_uv).boxed() }
pub fn uv_shrink_candidates(c: &UvCase) -> Vec<UvCase> { let mut v = Vec::new(); let _ = shrink_uv(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-136 (A2-1669) e2e case: the A2FPGA->RP2350 predictive bridge.
pub const E2E_MAX_INPUTS: usize = 40;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct E2eInput { pub kind: u8, pub p0: u32, pub p1: u32 }
impl E2eInput { fn new(kind: u8, p0: u32, p1: u32) -> Self { Self { kind, p0, p1 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct E2eCase { pub inputs: Vec<E2eInput> }
impl E2eCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > E2E_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 9 || i.p1 != 0 { return false; } }
                1 => { if i.p0 > 0 || i.p1 != 0 { return false; } }
                2 => { if i.p0 > 2 || i.p1 != 0 { return false; } }
                3 => { if i.p0 > 0 || i.p1 != 0 { return false; } }
                4 => { if i.p0 > 6 || i.p1 != 0 { return false; } }
                5 => { if i.p0 > 4 || i.p1 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64).sum::<u64>() }
}
pub fn e2e_witness_inputs() -> Vec<E2eInput> {
    let mut v = Vec::new();
    for p0 in 0..10u32 { v.push(E2eInput::new(0, p0, 0)); }
    v.push(E2eInput::new(1, 0, 0));
    for p0 in 0..3u32 { v.push(E2eInput::new(2, p0, 0)); }
    v.push(E2eInput::new(3, 0, 0));
    for p0 in 0..7u32 { v.push(E2eInput::new(4, p0, 0)); }
    for p0 in 0..5u32 { v.push(E2eInput::new(5, p0, 0)); }
    v
}
fn e2e_input(g: &mut Source) -> E2eInput {
    let k = g.int(0u32..6) as u8;
    match k {
        0 => E2eInput::new(k, g.int(0u32..=9), 0),
        2 => E2eInput::new(k, g.int(0u32..=2), 0),
        4 => E2eInput::new(k, g.int(0u32..=6), 0),
        5 => E2eInput::new(k, g.int(0u32..=4), 0),
        _ => E2eInput::new(k, 0, 0),
    }
}
fn gen_e2e(g: &mut Source) -> E2eCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = e2e_witness_inputs(); } else {
        let n = g.int(1u32..=E2E_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(e2e_input(g)); }
    }
    inputs.truncate(E2E_MAX_INPUTS);
    let c = E2eCase { inputs };
    if c.in_support() { c } else { E2eCase { inputs: e2e_witness_inputs() } }
}
fn shrink_e2e(c: &E2eCase, visitor: &mut dyn FnMut(E2eCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: E2eCase, visitor: &mut dyn FnMut(E2eCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_e2e(c: &E2eCase, g: &mut Source) -> E2eCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = e2e_input(g); }
    else if m.inputs.len() < E2E_MAX_INPUTS { m.inputs.push(e2e_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn e2e_gen() -> impl ephyra::Gen<Value = E2eCase> { gen_e2e.with_shrink(shrink_e2e).with_mutate(mutate_e2e).boxed() }
pub fn e2e_shrink_candidates(c: &E2eCase) -> Vec<E2eCase> { let mut v = Vec::new(); let _ = shrink_e2e(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }



/// ROCK-138 (A2-1673 rebased in A2-1675) wsu case: WPU streaming SHAKE256 MMIO + UOV-Ip verify.
pub const WSU_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WsuInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl WsuInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WsuCase { pub inputs: Vec<WsuInput> }
impl WsuCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WSU_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 5 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 7 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 1 || i.p1 > 34 || i.p2 > 1 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 7 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 7 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 5 || i.p1 > 2 || i.p2 > 3 || i.p3 != 0 { return false; } }
                7 => { if i.p0 > 1 || i.p1 > 1 || i.p2 > 1 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn wsu_witness_inputs() -> Vec<WsuInput> {
    let mut v = Vec::new();
    for p0 in 0..6u32 { for p1 in 0..3u32 { v.push(WsuInput::new(0, p0, p1, 0, 0)); } }
    for p0 in 0..8u32 { v.push(WsuInput::new(1, p0, 0, 0, 0)); }
    for (p0, p1, p2) in [(0u32, 0u32, 0u32), (0, 4, 0), (0, 6, 0), (0, 3, 1), (1, 34, 0), (1, 33, 0), (1, 3, 1)] { v.push(WsuInput::new(2, p0, p1, p2, 0)); }
    for p0 in 0..8u32 { v.push(WsuInput::new(3, p0, 0, 0, 0)); }
    for p0 in 0..8u32 { for p1 in 0..3u32 { v.push(WsuInput::new(4, p0, p1, 0, 0)); } }
    for p0 in 0..6u32 { v.push(WsuInput::new(5, p0, 0, 0, 0)); }
    for (p0, p1, p2) in [(1u32, 0u32, 0u32), (1, 1, 3), (1, 2, 0), (0, 0, 0), (5, 0, 3), (4, 1, 2), (3, 2, 3)] { v.push(WsuInput::new(6, p0, p1, p2, 0)); }
    for p0 in 0..2u32 { for p1 in 0..2u32 { for p2 in 0..2u32 { v.push(WsuInput::new(7, p0, p1, p2, 0)); } } }
    v
}
fn wsu_input(g: &mut Source) -> WsuInput {
    let k = g.int(0u32..8) as u8;
    match k {
        0 => WsuInput::new(k, g.int(0u32..=5), g.int(0u32..=2), 0, 0),
        1 => WsuInput::new(k, g.int(0u32..=7), 0, 0, 0),
        2 => WsuInput::new(k, g.int(0u32..=1), g.int(0u32..=34), g.int(0u32..=1), 0),
        3 => WsuInput::new(k, g.int(0u32..=7), 0, 0, 0),
        4 => WsuInput::new(k, g.int(0u32..=7), g.int(0u32..=2), 0, 0),
        5 => WsuInput::new(k, g.int(0u32..=5), 0, 0, 0),
        6 => WsuInput::new(k, g.int(0u32..=5), g.int(0u32..=2), g.int(0u32..=3), 0),
        _ => WsuInput::new(k, g.int(0u32..=1), g.int(0u32..=1), g.int(0u32..=1), 0),
    }
}
fn gen_wsu(g: &mut Source) -> WsuCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wsu_witness_inputs(); } else {
        let n = g.int(1u32..=WSU_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wsu_input(g)); }
    }
    inputs.truncate(WSU_MAX_INPUTS);
    let c = WsuCase { inputs };
    if c.in_support() { c } else { WsuCase { inputs: wsu_witness_inputs() } }
}
fn shrink_wsu(c: &WsuCase, visitor: &mut dyn FnMut(WsuCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WsuCase, visitor: &mut dyn FnMut(WsuCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wsu(c: &WsuCase, g: &mut Source) -> WsuCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wsu_input(g); }
    else if m.inputs.len() < WSU_MAX_INPUTS { m.inputs.push(wsu_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wsu_gen() -> impl ephyra::Gen<Value = WsuCase> { gen_wsu.with_shrink(shrink_wsu).with_mutate(mutate_wsu).boxed() }
pub fn wsu_shrink_candidates(c: &WsuCase) -> Vec<WsuCase> { let mut v = Vec::new(); let _ = shrink_wsu(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }



/// ROCK-139 (A2-1675) afr case: A2FPGA SDK streaming reducer + RTL handoff.
pub const AFR_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AfrInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl AfrInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AfrCase { pub inputs: Vec<AfrInput> }
impl AfrCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > AFR_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 1 || i.p1 > 1 || i.p2 > 3 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 7 || i.p1 > 7 || i.p2 > 1 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 8 || i.p1 > 1 || i.p2 > 1 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 2 || i.p1 > 4 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 5 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 6 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn afr_witness_inputs() -> Vec<AfrInput> {
    let mut v = Vec::new();
    for (p0, p1, p2) in [(1u32,1u32,0u32),(1,1,1),(1,1,2),(1,1,3),(0,1,0),(1,0,0)] { v.push(AfrInput::new(0, p0, p1, p2, 0)); }
    for (p0, mi) in [1u32,3,1,3,2,5,3,1].iter().enumerate() { v.push(AfrInput::new(1, p0 as u32, *mi, 0, 0)); v.push(AfrInput::new(1, p0 as u32, 0, 0, 0)); v.push(AfrInput::new(1, p0 as u32, 7, 1, 0)); }
    for p0 in 0..9u32 { for (p1, p2) in [(1u32,0u32),(1,1),(0,0)] { v.push(AfrInput::new(2, p0, p1, p2, 0)); } }
    for p0 in 0..3u32 { for p1 in 0..5u32 { v.push(AfrInput::new(3, p0, p1, 0, 0)); } }
    for p0 in 0..6u32 { v.push(AfrInput::new(4, p0, 0, 0, 0)); } v.push(AfrInput::new(4, 2, 1, 0, 0)); v.push(AfrInput::new(4, 1, 1, 0, 0));
    for p0 in 0..7u32 { v.push(AfrInput::new(5, p0, 0, 0, 0)); }
    for p0 in 0..6u32 { v.push(AfrInput::new(6, p0, 0, 0, 0)); }
    v
}
fn afr_input(g: &mut Source) -> AfrInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => AfrInput::new(k, g.int(0u32..=1), g.int(0u32..=1), g.int(0u32..=3), 0),
        1 => AfrInput::new(k, g.int(0u32..=7), g.int(0u32..=7), g.int(0u32..=1), 0),
        2 => AfrInput::new(k, g.int(0u32..=8), g.int(0u32..=1), g.int(0u32..=1), 0),
        3 => AfrInput::new(k, g.int(0u32..=2), g.int(0u32..=4), 0, 0),
        4 => AfrInput::new(k, g.int(0u32..=5), g.int(0u32..=1), 0, 0),
        5 => AfrInput::new(k, g.int(0u32..=6), 0, 0, 0),
        _ => AfrInput::new(k, g.int(0u32..=5), 0, 0, 0),
    }
}
fn gen_afr(g: &mut Source) -> AfrCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = afr_witness_inputs(); } else {
        let n = g.int(1u32..=AFR_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(afr_input(g)); }
    }
    inputs.truncate(AFR_MAX_INPUTS);
    let c = AfrCase { inputs };
    if c.in_support() { c } else { AfrCase { inputs: afr_witness_inputs() } }
}
fn shrink_afr(c: &AfrCase, visitor: &mut dyn FnMut(AfrCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: AfrCase, visitor: &mut dyn FnMut(AfrCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_afr(c: &AfrCase, g: &mut Source) -> AfrCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = afr_input(g); }
    else if m.inputs.len() < AFR_MAX_INPUTS { m.inputs.push(afr_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn afr_gen() -> impl ephyra::Gen<Value = AfrCase> { gen_afr.with_shrink(shrink_afr).with_mutate(mutate_afr).boxed() }
pub fn afr_shrink_candidates(c: &AfrCase) -> Vec<AfrCase> { let mut v = Vec::new(); let _ = shrink_afr(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-140 (A2-1678) wbc case: WPU bus-snooped coherence contract.
pub const WBC_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WbcInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl WbcInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WbcCase { pub inputs: Vec<WbcInput> }
impl WbcCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WBC_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 7 || i.p1 > 1 || i.p2 > 255 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 7 || i.p1 > 5 || i.p2 > 1 || i.p3 > 1 { return false; } }
                4 => { if i.p0 > 5 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn wbc_witness_inputs() -> Vec<WbcInput> {
    let mut v = Vec::new();
    for p0 in 0..4u32 { v.push(WbcInput::new(0, p0, 0, 0, 0)); }
    for p0 in 0..8u32 { v.push(WbcInput::new(1, p0, 0, 3, 0)); v.push(WbcInput::new(1, p0, 1, 3, 0)); }
    v.push(WbcInput::new(1, 6, 0, 71, 0)); v.push(WbcInput::new(1, 6, 0, 64, 0));
    for p0 in 0..6u32 { v.push(WbcInput::new(2, p0, 0, 0, 0)); }
    for (p0, p1, p2, p3) in [(3u32,0u32,0u32,0u32),(2,4,0,0),(1,4,0,0),(0,5,0,0),(3,0,1,0),(3,0,0,1),(2,0,0,1),(7,5,0,0)] { v.push(WbcInput::new(3, p0, p1, p2, p3)); }
    for p0 in 0..6u32 { v.push(WbcInput::new(4, p0, 0, 0, 0)); v.push(WbcInput::new(4, p0, 1, 0, 0)); }
    for p0 in 0..6u32 { v.push(WbcInput::new(5, p0, 0, 0, 0)); }
    for p0 in 0..6u32 { v.push(WbcInput::new(6, p0, 0, 0, 0)); }
    v
}
fn wbc_input(g: &mut Source) -> WbcInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => WbcInput::new(k, g.int(0u32..=3), 0, 0, 0),
        1 => WbcInput::new(k, g.int(0u32..=7), g.int(0u32..=1), g.int(0u32..=63), 0),
        2 => WbcInput::new(k, g.int(0u32..=5), 0, 0, 0),
        3 => WbcInput::new(k, g.int(0u32..=7), g.int(0u32..=5), g.int(0u32..=1), g.int(0u32..=1)),
        4 => WbcInput::new(k, g.int(0u32..=5), g.int(0u32..=1), 0, 0),
        5 => WbcInput::new(k, g.int(0u32..=5), 0, 0, 0),
        _ => WbcInput::new(k, g.int(0u32..=5), 0, 0, 0),
    }
}
fn gen_wbc(g: &mut Source) -> WbcCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wbc_witness_inputs(); } else {
        let n = g.int(1u32..=WBC_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wbc_input(g)); }
    }
    inputs.truncate(WBC_MAX_INPUTS);
    let c = WbcCase { inputs };
    if c.in_support() { c } else { WbcCase { inputs: wbc_witness_inputs() } }
}
fn shrink_wbc(c: &WbcCase, visitor: &mut dyn FnMut(WbcCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WbcCase, visitor: &mut dyn FnMut(WbcCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wbc(c: &WbcCase, g: &mut Source) -> WbcCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wbc_input(g); }
    else if m.inputs.len() < WBC_MAX_INPUTS { m.inputs.push(wbc_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wbc_gen() -> impl ephyra::Gen<Value = WbcCase> { gen_wbc.with_shrink(shrink_wbc).with_mutate(mutate_wbc).boxed() }
pub fn wbc_shrink_candidates(c: &WbcCase) -> Vec<WbcCase> { let mut v = Vec::new(); let _ = shrink_wbc(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-141 (A2-1681) bpr case: Bank-1 PTY busy-refusal contract.
pub const BPR_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BprInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl BprInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct BprCase { pub inputs: Vec<BprInput> }
impl BprCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > BPR_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 3 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 4 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 15 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 4 || i.p1 > 7 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 6 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn bpr_witness_inputs() -> Vec<BprInput> {
    let mut v = Vec::new();
    for p0 in 0..4u32 { v.push(BprInput::new(0, p0, 2, 0, 0)); }
    for p0 in 0..3u32 { v.push(BprInput::new(1, p0, 0, 0, 0)); v.push(BprInput::new(2, p0, 0, 0, 0)); }
    for p0 in 0..5u32 { v.push(BprInput::new(3, p0, 0, 0, 0)); }
    for (p0, p1) in [(0u32,0u32),(1,0),(15,0),(15,1),(2,0),(4,1),(8,0),(5,0),(10,1)] { v.push(BprInput::new(4, p0, p1, 0, 0)); }
    for p0 in 0..5u32 { v.push(BprInput::new(5, p0, 3, 0, 0)); }
    for p0 in 0..7u32 { v.push(BprInput::new(6, p0, 0, 0, 0)); }
    v
}
fn bpr_input(g: &mut Source) -> BprInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => BprInput::new(k, g.int(0u32..=3), g.int(0u32..=3), 0, 0),
        1 | 2 => BprInput::new(k, g.int(0u32..=2), 0, 0, 0),
        3 => BprInput::new(k, g.int(0u32..=4), 0, 0, 0),
        4 => BprInput::new(k, g.int(0u32..=15), g.int(0u32..=1), 0, 0),
        5 => BprInput::new(k, g.int(0u32..=4), g.int(0u32..=7), 0, 0),
        _ => BprInput::new(k, g.int(0u32..=6), 0, 0, 0),
    }
}
fn gen_bpr(g: &mut Source) -> BprCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = bpr_witness_inputs(); } else {
        let n = g.int(1u32..=BPR_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(bpr_input(g)); }
    }
    inputs.truncate(BPR_MAX_INPUTS);
    let c = BprCase { inputs };
    if c.in_support() { c } else { BprCase { inputs: bpr_witness_inputs() } }
}
fn shrink_bpr(c: &BprCase, visitor: &mut dyn FnMut(BprCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: BprCase, visitor: &mut dyn FnMut(BprCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_bpr(c: &BprCase, g: &mut Source) -> BprCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = bpr_input(g); }
    else if m.inputs.len() < BPR_MAX_INPUTS { m.inputs.push(bpr_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn bpr_gen() -> impl ephyra::Gen<Value = BprCase> { gen_bpr.with_shrink(shrink_bpr).with_mutate(mutate_bpr).boxed() }
pub fn bpr_shrink_candidates(c: &BprCase) -> Vec<BprCase> { let mut v = Vec::new(); let _ = shrink_bpr(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-142 (A2-1691) fcs case: FPGA CRC_SEED streaming contract.
pub const FCS_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct FcsInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl FcsInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct FcsCase { pub inputs: Vec<FcsInput> }
impl FcsCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > FCS_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 7 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 3 || i.p1 > 8 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 1 || i.p1 > 1 || i.p2 > 3 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 3 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 7 || i.p1 > 5 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn fcs_witness_inputs() -> Vec<FcsInput> {
    let mut v = Vec::new();
    for p0 in 0..8u32 { v.push(FcsInput::new(0, p0, 2, 0, 0)); }
    for p0 in 0..4u32 { v.push(FcsInput::new(1, p0, 1, 0, 0)); }
    v.push(FcsInput::new(1, 0, 8, 0, 0)); v.push(FcsInput::new(1, 0, 4, 0, 0));
    for (p0, p1, p2) in [(1u32,1u32,0u32),(0,1,0),(1,0,0),(1,1,1),(1,1,2),(1,1,3),(0,0,1)] { v.push(FcsInput::new(2, p0, p1, p2, 0)); }
    for p0 in 0..3u32 { v.push(FcsInput::new(3, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { v.push(FcsInput::new(4, p0, 1, 0, 0)); }
    for p0 in 0..6u32 { v.push(FcsInput::new(5, p0, 0, 0, 0)); }
    for p0 in 0..8u32 { v.push(FcsInput::new(6, p0, 3, 0, 0)); }
    v
}
fn fcs_input(g: &mut Source) -> FcsInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => FcsInput::new(k, g.int(0u32..=7), g.int(0u32..=3), 0, 0),
        1 => FcsInput::new(k, g.int(0u32..=3), g.int(0u32..=8), 0, 0),
        2 => FcsInput::new(k, g.int(0u32..=1), g.int(0u32..=1), g.int(0u32..=3), 0),
        3 => FcsInput::new(k, g.int(0u32..=2), 0, 0, 0),
        4 => FcsInput::new(k, g.int(0u32..=3), g.int(0u32..=3), 0, 0),
        5 => FcsInput::new(k, g.int(0u32..=5), 0, 0, 0),
        _ => FcsInput::new(k, g.int(0u32..=7), g.int(0u32..=5), 0, 0),
    }
}
fn gen_fcs(g: &mut Source) -> FcsCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = fcs_witness_inputs(); } else {
        let n = g.int(1u32..=FCS_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(fcs_input(g)); }
    }
    inputs.truncate(FCS_MAX_INPUTS);
    let c = FcsCase { inputs };
    if c.in_support() { c } else { FcsCase { inputs: fcs_witness_inputs() } }
}
fn shrink_fcs(c: &FcsCase, visitor: &mut dyn FnMut(FcsCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: FcsCase, visitor: &mut dyn FnMut(FcsCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_fcs(c: &FcsCase, g: &mut Source) -> FcsCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = fcs_input(g); }
    else if m.inputs.len() < FCS_MAX_INPUTS { m.inputs.push(fcs_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn fcs_gen() -> impl ephyra::Gen<Value = FcsCase> { gen_fcs.with_shrink(shrink_fcs).with_mutate(mutate_fcs).boxed() }
pub fn fcs_shrink_candidates(c: &FcsCase) -> Vec<FcsCase> { let mut v = Vec::new(); let _ = shrink_fcs(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-143 (A2-1691) wpm case: wpupred + multibank contract.
pub const WPM_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WpmInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl WpmInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WpmCase { pub inputs: Vec<WpmInput> }
impl WpmCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > WPM_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 4 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 1 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 4 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 4 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 7 || i.p1 > 3 || i.p2 > 2 || i.p3 > 3 { return false; } }
                6 => { if i.p0 > 6 || i.p1 > 5 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn wpm_witness_inputs() -> Vec<WpmInput> {
    let mut v = Vec::new();
    for p0 in 0..5u32 { v.push(WpmInput::new(0, p0, 0, 0, 0)); }
    for (p0, p1) in [(1u32,0u32),(0,0),(1,1),(0,1)] { v.push(WpmInput::new(1, p0, p1, 0, 0)); }
    for p0 in 0..5u32 { v.push(WpmInput::new(2, p0, 0, 0, 0)); }
    v.push(WpmInput::new(2, 0, 1, 0, 0));
    for p0 in 0..5u32 { v.push(WpmInput::new(3, p0, 0, 0, 0)); v.push(WpmInput::new(3, p0, 1, 0, 0)); }
    for p0 in 0..6u32 { v.push(WpmInput::new(4, p0, 0, 0, 0)); }
    for (p0, p1, p2, p3) in [(7u32,3u32,0u32,3u32),(0,0,0,0),(1,0,0,0),(2,2,0,1),(3,1,1,1),(3,3,2,3),(5,1,0,0)] { v.push(WpmInput::new(5, p0, p1, p2, p3)); }
    for p0 in 0..7u32 { v.push(WpmInput::new(6, p0, 2, 0, 0)); }
    v
}
fn wpm_input(g: &mut Source) -> WpmInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => WpmInput::new(k, g.int(0u32..=4), 0, 0, 0),
        1 => WpmInput::new(k, g.int(0u32..=1), g.int(0u32..=1), 0, 0),
        2 => WpmInput::new(k, g.int(0u32..=4), g.int(0u32..=1), 0, 0),
        3 => WpmInput::new(k, g.int(0u32..=4), g.int(0u32..=1), 0, 0),
        4 => WpmInput::new(k, g.int(0u32..=5), 0, 0, 0),
        5 => WpmInput::new(k, g.int(0u32..=7), g.int(0u32..=3), g.int(0u32..=2), g.int(0u32..=3)),
        _ => WpmInput::new(k, g.int(0u32..=6), g.int(0u32..=5), 0, 0),
    }
}
fn gen_wpm(g: &mut Source) -> WpmCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = wpm_witness_inputs(); } else {
        let n = g.int(1u32..=WPM_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(wpm_input(g)); }
    }
    inputs.truncate(WPM_MAX_INPUTS);
    let c = WpmCase { inputs };
    if c.in_support() { c } else { WpmCase { inputs: wpm_witness_inputs() } }
}
fn shrink_wpm(c: &WpmCase, visitor: &mut dyn FnMut(WpmCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: WpmCase, visitor: &mut dyn FnMut(WpmCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_wpm(c: &WpmCase, g: &mut Source) -> WpmCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = wpm_input(g); }
    else if m.inputs.len() < WPM_MAX_INPUTS { m.inputs.push(wpm_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn wpm_gen() -> impl ephyra::Gen<Value = WpmCase> { gen_wpm.with_shrink(shrink_wpm).with_mutate(mutate_wpm).boxed() }
pub fn wpm_shrink_candidates(c: &WpmCase) -> Vec<WpmCase> { let mut v = Vec::new(); let _ = shrink_wpm(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-144 (A2-1695) mlr case: FPGA multi-lane reducer contract.
pub const MLR_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MlrInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl MlrInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MlrCase { pub inputs: Vec<MlrInput> }
impl MlrCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > MLR_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 7 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 4 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 7 || i.p1 > 4 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 3 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 7 || i.p1 > 3 || i.p2 > 1 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 5 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn mlr_witness_inputs() -> Vec<MlrInput> {
    let mut v = Vec::new();
    for p0 in 0..8u32 { v.push(MlrInput::new(0, p0, 0, 0, 0)); }
    for p0 in 0..5u32 { v.push(MlrInput::new(1, p0, 0, 0, 0)); }
    v.push(MlrInput::new(1, 2, 0, 0, 0)); v.push(MlrInput::new(1, 3, 1, 0, 0));
    for p0 in 0..8u32 { v.push(MlrInput::new(2, p0, 2, 0, 0)); }
    for p0 in 0..4u32 { v.push(MlrInput::new(3, p0, 0, 0, 0)); }
    v.push(MlrInput::new(3, 0, 1, 0, 0));
    for (p0, p1, p2) in [(7u32,0u32,0u32),(1,0,0),(2,0,0),(4,0,0),(0,0,0),(7,1,0),(7,2,0),(7,3,0),(7,0,1)] { v.push(MlrInput::new(4, p0, p1, p2, 0)); }
    for p0 in 0..6u32 { v.push(MlrInput::new(5, p0, 3, 0, 0)); }
    for p0 in 0..6u32 { v.push(MlrInput::new(6, p0, 0, 0, 0)); }
    v
}
fn mlr_input(g: &mut Source) -> MlrInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => MlrInput::new(k, g.int(0u32..=7), 0, 0, 0),
        1 => MlrInput::new(k, g.int(0u32..=4), g.int(0u32..=3), 0, 0),
        2 => MlrInput::new(k, g.int(0u32..=7), g.int(0u32..=4), 0, 0),
        3 => MlrInput::new(k, g.int(0u32..=3), g.int(0u32..=1), 0, 0),
        4 => MlrInput::new(k, g.int(0u32..=7), g.int(0u32..=3), g.int(0u32..=1), 0),
        5 => MlrInput::new(k, g.int(0u32..=5), g.int(0u32..=3), 0, 0),
        _ => MlrInput::new(k, g.int(0u32..=5), 0, 0, 0),
    }
}
fn gen_mlr(g: &mut Source) -> MlrCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = mlr_witness_inputs(); } else {
        let n = g.int(1u32..=MLR_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(mlr_input(g)); }
    }
    inputs.truncate(MLR_MAX_INPUTS);
    let c = MlrCase { inputs };
    if c.in_support() { c } else { MlrCase { inputs: mlr_witness_inputs() } }
}
fn shrink_mlr(c: &MlrCase, visitor: &mut dyn FnMut(MlrCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: MlrCase, visitor: &mut dyn FnMut(MlrCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_mlr(c: &MlrCase, g: &mut Source) -> MlrCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = mlr_input(g); }
    else if m.inputs.len() < MLR_MAX_INPUTS { m.inputs.push(mlr_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn mlr_gen() -> impl ephyra::Gen<Value = MlrCase> { gen_mlr.with_shrink(shrink_mlr).with_mutate(mutate_mlr).boxed() }
pub fn mlr_shrink_candidates(c: &MlrCase) -> Vec<MlrCase> { let mut v = Vec::new(); let _ = shrink_mlr(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-145 (A2-1695) mwp case: WPU multi-window prefetch contract.
pub const MWP_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MwpInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl MwpInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MwpCase { pub inputs: Vec<MwpInput> }
impl MwpCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > MWP_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 3 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 5 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 4 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 3 || i.p1 > 1 || i.p2 > 1 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 3 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn mwp_witness_inputs() -> Vec<MwpInput> {
    let mut v = Vec::new();
    for p0 in 0..4u32 { v.push(MwpInput::new(0, p0, 0, 0, 0)); }
    v.push(MwpInput::new(0, 0, 1, 0, 0));
    for p0 in 0..6u32 { v.push(MwpInput::new(1, p0, 0, 0, 0)); }
    v.push(MwpInput::new(1, 2, 1, 0, 0));
    for p0 in 0..5u32 { v.push(MwpInput::new(2, p0, 1, 0, 0)); }
    for (p0, p1, p2) in [(0u32,0u32,0u32),(0,1,0),(1,0,0),(1,1,0),(2,0,1),(3,0,0)] { v.push(MwpInput::new(3, p0, p1, p2, 0)); }
    for p0 in 0..6u32 { v.push(MwpInput::new(4, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { v.push(MwpInput::new(5, p0, 2, 0, 0)); }
    for p0 in 0..6u32 { v.push(MwpInput::new(6, p0, 0, 0, 0)); }
    v
}
fn mwp_input(g: &mut Source) -> MwpInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => MwpInput::new(k, g.int(0u32..=3), g.int(0u32..=1), 0, 0),
        1 => MwpInput::new(k, g.int(0u32..=5), g.int(0u32..=1), 0, 0),
        2 => MwpInput::new(k, g.int(0u32..=4), g.int(0u32..=3), 0, 0),
        3 => MwpInput::new(k, g.int(0u32..=3), g.int(0u32..=1), g.int(0u32..=1), 0),
        4 => MwpInput::new(k, g.int(0u32..=5), 0, 0, 0),
        5 => MwpInput::new(k, g.int(0u32..=3), g.int(0u32..=3), 0, 0),
        _ => MwpInput::new(k, g.int(0u32..=5), 0, 0, 0),
    }
}
fn gen_mwp(g: &mut Source) -> MwpCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = mwp_witness_inputs(); } else {
        let n = g.int(1u32..=MWP_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(mwp_input(g)); }
    }
    inputs.truncate(MWP_MAX_INPUTS);
    let c = MwpCase { inputs };
    if c.in_support() { c } else { MwpCase { inputs: mwp_witness_inputs() } }
}
fn shrink_mwp(c: &MwpCase, visitor: &mut dyn FnMut(MwpCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: MwpCase, visitor: &mut dyn FnMut(MwpCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_mwp(c: &MwpCase, g: &mut Source) -> MwpCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = mwp_input(g); }
    else if m.inputs.len() < MWP_MAX_INPUTS { m.inputs.push(mwp_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn mwp_gen() -> impl ephyra::Gen<Value = MwpCase> { gen_mwp.with_shrink(shrink_mwp).with_mutate(mutate_mwp).boxed() }
pub fn mwp_shrink_candidates(c: &MwpCase) -> Vec<MwpCase> { let mut v = Vec::new(); let _ = shrink_mwp(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-146 (A2-1697) d4f case: DRIVE4-MASTER-FOLD contract.
pub const D4F_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct D4fInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl D4fInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct D4fCase { pub inputs: Vec<D4fInput> }
impl D4fCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > D4F_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 8 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 5 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 7 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn d4f_witness_inputs() -> Vec<D4fInput> {
    let mut v = Vec::new();
    for p0 in 0..9u32 { v.push(D4fInput::new(0, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { v.push(D4fInput::new(1, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { v.push(D4fInput::new(2, p0, 0, 0, 0)); }
    for p0 in 0..6u32 { v.push(D4fInput::new(3, p0, 0, 0, 0)); }
    v.push(D4fInput::new(3, 4, 1, 0, 0));
    for p0 in 0..4u32 { v.push(D4fInput::new(4, p0, 0, 0, 0)); }
    for p0 in 0..8u32 { v.push(D4fInput::new(5, p0, 0, 0, 0)); }
    for p0 in 0..6u32 { v.push(D4fInput::new(6, p0, 0, 0, 0)); }
    v
}
fn d4f_input(g: &mut Source) -> D4fInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => D4fInput::new(k, g.int(0u32..=8), 0, 0, 0),
        1 | 2 | 4 => D4fInput::new(k, g.int(0u32..=3), 0, 0, 0),
        3 => D4fInput::new(k, g.int(0u32..=5), g.int(0u32..=1), 0, 0),
        5 => D4fInput::new(k, g.int(0u32..=7), 0, 0, 0),
        _ => D4fInput::new(k, g.int(0u32..=5), 0, 0, 0),
    }
}
fn gen_d4f(g: &mut Source) -> D4fCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = d4f_witness_inputs(); } else {
        let n = g.int(1u32..=D4F_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(d4f_input(g)); }
    }
    inputs.truncate(D4F_MAX_INPUTS);
    let c = D4fCase { inputs };
    if c.in_support() { c } else { D4fCase { inputs: d4f_witness_inputs() } }
}
fn shrink_d4f(c: &D4fCase, visitor: &mut dyn FnMut(D4fCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: D4fCase, visitor: &mut dyn FnMut(D4fCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_d4f(c: &D4fCase, g: &mut Source) -> D4fCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = d4f_input(g); }
    else if m.inputs.len() < D4F_MAX_INPUTS { m.inputs.push(d4f_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn d4f_gen() -> impl ephyra::Gen<Value = D4fCase> { gen_d4f.with_shrink(shrink_d4f).with_mutate(mutate_d4f).boxed() }
pub fn d4f_shrink_candidates(c: &D4fCase) -> Vec<D4fCase> { let mut v = Vec::new(); let _ = shrink_d4f(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-147 (A2-1697) hfs case: harness fail-fast + a2xterm scorer.
pub const HFS_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HfsInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl HfsInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HfsCase { pub inputs: Vec<HfsInput> }
impl HfsCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > HFS_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 5 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 1 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 3 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 4 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn hfs_witness_inputs() -> Vec<HfsInput> {
    let mut v = Vec::new();
    for p0 in 0..6u32 { v.push(HfsInput::new(0, p0, 0, 0, 0)); v.push(HfsInput::new(0, p0, 1, 0, 0)); }
    v.push(HfsInput::new(0, 0, 2, 0, 0)); v.push(HfsInput::new(0, 0, 3, 0, 0));
    for (p0, p1) in [(0u32,0u32),(1,0),(0,1),(1,1)] { v.push(HfsInput::new(1, p0, p1, 0, 0)); }
    for p0 in 0..4u32 { v.push(HfsInput::new(2, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { v.push(HfsInput::new(3, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { v.push(HfsInput::new(4, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { v.push(HfsInput::new(5, p0, 1, 0, 0)); }
    for p0 in 0..5u32 { v.push(HfsInput::new(6, p0, 0, 0, 0)); }
    v
}
fn hfs_input(g: &mut Source) -> HfsInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => HfsInput::new(k, g.int(0u32..=5), g.int(0u32..=3), 0, 0),
        1 => HfsInput::new(k, g.int(0u32..=1), g.int(0u32..=1), 0, 0),
        2 | 3 | 4 => HfsInput::new(k, g.int(0u32..=3), 0, 0, 0),
        5 => HfsInput::new(k, g.int(0u32..=3), g.int(0u32..=3), 0, 0),
        _ => HfsInput::new(k, g.int(0u32..=4), 0, 0, 0),
    }
}
fn gen_hfs(g: &mut Source) -> HfsCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = hfs_witness_inputs(); } else {
        let n = g.int(1u32..=HFS_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(hfs_input(g)); }
    }
    inputs.truncate(HFS_MAX_INPUTS);
    let c = HfsCase { inputs };
    if c.in_support() { c } else { HfsCase { inputs: hfs_witness_inputs() } }
}
fn shrink_hfs(c: &HfsCase, visitor: &mut dyn FnMut(HfsCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: HfsCase, visitor: &mut dyn FnMut(HfsCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_hfs(c: &HfsCase, g: &mut Source) -> HfsCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = hfs_input(g); }
    else if m.inputs.len() < HFS_MAX_INPUTS { m.inputs.push(hfs_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn hfs_gen() -> impl ephyra::Gen<Value = HfsCase> { gen_hfs.with_shrink(shrink_hfs).with_mutate(mutate_hfs).boxed() }
pub fn hfs_shrink_candidates(c: &HfsCase) -> Vec<HfsCase> { let mut v = Vec::new(); let _ = shrink_hfs(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-148 (A2-1734) cwo case: userland cycle-opt waves 1-2 contract.
pub const CWO_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CwoInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl CwoInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CwoCase { pub inputs: Vec<CwoInput> }
impl CwoCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > CWO_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 6 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 7 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 5 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 6 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn cwo_witness_inputs() -> Vec<CwoInput> {
    let mut v = Vec::new();
    for p0 in 0..7u32 { v.push(CwoInput::new(0, p0, 0, 0, 0)); }
    for p0 in 0..8u32 { v.push(CwoInput::new(1, p0, 0, 0, 0)); }
    for p0 in 0..6u32 { v.push(CwoInput::new(2, p0, 0, 0, 0)); }
    for p0 in 0..6u32 { v.push(CwoInput::new(3, p0, 0, 0, 0)); }
    v.push(CwoInput::new(3, 1, 1, 0, 0)); v.push(CwoInput::new(3, 1, 2, 0, 0));
    for p0 in 0..6u32 { v.push(CwoInput::new(4, p0, 0, 0, 0)); }
    for p0 in 0..7u32 { v.push(CwoInput::new(5, p0, 0, 0, 0)); }
    for p0 in 0..6u32 { v.push(CwoInput::new(6, p0, 0, 0, 0)); }
    v
}
fn cwo_input(g: &mut Source) -> CwoInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => CwoInput::new(k, g.int(0u32..=6), 0, 0, 0),
        1 => CwoInput::new(k, g.int(0u32..=7), 0, 0, 0),
        2 => CwoInput::new(k, g.int(0u32..=5), 0, 0, 0),
        3 => CwoInput::new(k, g.int(0u32..=5), g.int(0u32..=2), 0, 0),
        4 => CwoInput::new(k, g.int(0u32..=5), 0, 0, 0),
        5 => CwoInput::new(k, g.int(0u32..=6), 0, 0, 0),
        _ => CwoInput::new(k, g.int(0u32..=5), 0, 0, 0),
    }
}
fn gen_cwo(g: &mut Source) -> CwoCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = cwo_witness_inputs(); } else {
        let n = g.int(1u32..=CWO_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(cwo_input(g)); }
    }
    inputs.truncate(CWO_MAX_INPUTS);
    let c = CwoCase { inputs };
    if c.in_support() { c } else { CwoCase { inputs: cwo_witness_inputs() } }
}
fn shrink_cwo(c: &CwoCase, visitor: &mut dyn FnMut(CwoCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: CwoCase, visitor: &mut dyn FnMut(CwoCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_cwo(c: &CwoCase, g: &mut Source) -> CwoCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = cwo_input(g); }
    else if m.inputs.len() < CWO_MAX_INPUTS { m.inputs.push(cwo_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn cwo_gen() -> impl ephyra::Gen<Value = CwoCase> { gen_cwo.with_shrink(shrink_cwo).with_mutate(mutate_cwo).boxed() }
pub fn cwo_shrink_candidates(c: &CwoCase) -> Vec<CwoCase> { let mut v = Vec::new(); let _ = shrink_cwo(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-149 (A2-1734) tw9 case: tinyfmt wave-9 headroom contract.
pub const TW9_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Tw9Input { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl Tw9Input { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Tw9Case { pub inputs: Vec<Tw9Input> }
impl Tw9Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > TW9_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 5 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 5 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 5 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 5 || i.p1 > 3 || i.p2 > 1 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 4 || i.p1 > 3 || i.p2 > 1 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 4 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn tw9_witness_inputs() -> Vec<Tw9Input> {
    let mut v = Vec::new();
    for p0 in 0..6u32 { v.push(Tw9Input::new(0, p0, 0, 0, 0)); }
    v.push(Tw9Input::new(0, 3, 1, 0, 0)); v.push(Tw9Input::new(0, 3, 2, 0, 0));
    for p0 in 0..6u32 { v.push(Tw9Input::new(1, p0, 2, 0, 0)); }
    v.push(Tw9Input::new(1, 2, 3, 0, 0));
    for p0 in 0..6u32 { v.push(Tw9Input::new(2, p0, 2, 0, 0)); }
    for p0 in 0..6u32 { v.push(Tw9Input::new(3, p0, 2, 0, 0)); v.push(Tw9Input::new(3, p0, 2, 1, 0)); }
    for p0 in 0..5u32 { v.push(Tw9Input::new(4, p0, 2, 0, 0)); v.push(Tw9Input::new(4, p0, 2, 1, 0)); }
    for (p0, p1) in [(0u32,0u32),(1,0),(2,0),(3,0),(4,0),(0,1),(4,1)] { v.push(Tw9Input::new(5, p0, p1, 0, 0)); }
    for p0 in 0..6u32 { v.push(Tw9Input::new(6, p0, 0, 0, 0)); }
    v
}
fn tw9_input(g: &mut Source) -> Tw9Input {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => Tw9Input::new(k, g.int(0u32..=5), g.int(0u32..=2), 0, 0),
        1 | 2 => Tw9Input::new(k, g.int(0u32..=5), g.int(0u32..=3), 0, 0),
        3 => Tw9Input::new(k, g.int(0u32..=5), g.int(0u32..=3), g.int(0u32..=1), 0),
        4 => Tw9Input::new(k, g.int(0u32..=4), g.int(0u32..=3), g.int(0u32..=1), 0),
        5 => Tw9Input::new(k, g.int(0u32..=4), g.int(0u32..=1), 0, 0),
        _ => Tw9Input::new(k, g.int(0u32..=5), 0, 0, 0),
    }
}
fn gen_tw9(g: &mut Source) -> Tw9Case {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = tw9_witness_inputs(); } else {
        let n = g.int(1u32..=TW9_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(tw9_input(g)); }
    }
    inputs.truncate(TW9_MAX_INPUTS);
    let c = Tw9Case { inputs };
    if c.in_support() { c } else { Tw9Case { inputs: tw9_witness_inputs() } }
}
fn shrink_tw9(c: &Tw9Case, visitor: &mut dyn FnMut(Tw9Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: Tw9Case, visitor: &mut dyn FnMut(Tw9Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_tw9(c: &Tw9Case, g: &mut Source) -> Tw9Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = tw9_input(g); }
    else if m.inputs.len() < TW9_MAX_INPUTS { m.inputs.push(tw9_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn tw9_gen() -> impl ephyra::Gen<Value = Tw9Case> { gen_tw9.with_shrink(shrink_tw9).with_mutate(mutate_tw9).boxed() }
pub fn tw9_shrink_candidates(c: &Tw9Case) -> Vec<Tw9Case> { let mut v = Vec::new(); let _ = shrink_tw9(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-150 (A2-1738) dpc case: direct PTY/console busy contract.
pub const DPC_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DpcInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl DpcInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DpcCase { pub inputs: Vec<DpcInput> }
impl DpcCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > DPC_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 3 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 4 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 15 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 5 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 5 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn dpc_witness_inputs() -> Vec<DpcInput> {
    let mut v = Vec::new();
    for p0 in 0..4u32 { v.push(DpcInput::new(0, p0, 2, 0, 0)); }
    for p0 in 0..3u32 { v.push(DpcInput::new(1, p0, 0, 0, 0)); v.push(DpcInput::new(2, p0, 0, 0, 0)); }
    for p0 in 0..5u32 { v.push(DpcInput::new(3, p0, 0, 0, 0)); }
    for (p0, p1) in [(0u32,0u32),(1,0),(15,0),(15,1),(2,0),(4,1),(8,0),(5,1),(10,0)] { v.push(DpcInput::new(4, p0, p1, 0, 0)); }
    for p0 in 0..6u32 { v.push(DpcInput::new(5, p0, 0, 0, 0)); }
    v.push(DpcInput::new(5, 0, 1, 0, 0)); v.push(DpcInput::new(5, 1, 1, 0, 0));
    for p0 in 0..6u32 { v.push(DpcInput::new(6, p0, 1, 0, 0)); }
    v
}
fn dpc_input(g: &mut Source) -> DpcInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 => DpcInput::new(k, g.int(0u32..=3), g.int(0u32..=3), 0, 0),
        1 | 2 => DpcInput::new(k, g.int(0u32..=2), 0, 0, 0),
        3 => DpcInput::new(k, g.int(0u32..=4), 0, 0, 0),
        4 => DpcInput::new(k, g.int(0u32..=15), g.int(0u32..=1), 0, 0),
        5 => DpcInput::new(k, g.int(0u32..=5), g.int(0u32..=1), 0, 0),
        _ => DpcInput::new(k, g.int(0u32..=5), g.int(0u32..=3), 0, 0),
    }
}
fn gen_dpc(g: &mut Source) -> DpcCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = dpc_witness_inputs(); } else {
        let n = g.int(1u32..=DPC_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(dpc_input(g)); }
    }
    inputs.truncate(DPC_MAX_INPUTS);
    let c = DpcCase { inputs };
    if c.in_support() { c } else { DpcCase { inputs: dpc_witness_inputs() } }
}
fn shrink_dpc(c: &DpcCase, visitor: &mut dyn FnMut(DpcCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: DpcCase, visitor: &mut dyn FnMut(DpcCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_dpc(c: &DpcCase, g: &mut Source) -> DpcCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = dpc_input(g); }
    else if m.inputs.len() < DPC_MAX_INPUTS { m.inputs.push(dpc_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn dpc_gen() -> impl ephyra::Gen<Value = DpcCase> { gen_dpc.with_shrink(shrink_dpc).with_mutate(mutate_dpc).boxed() }
pub fn dpc_shrink_candidates(c: &DpcCase) -> Vec<DpcCase> { let mut v = Vec::new(); let _ = shrink_dpc(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

/// ROCK-151 (A2-1738) twn case: tinyfmt wave-10 headroom contract.
pub const TWN_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TwnInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl TwnInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct TwnCase { pub inputs: Vec<TwnInput> }
impl TwnCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > TWN_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 4 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 4 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 4 || i.p1 > 5 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 3 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 5 || i.p1 > 3 || i.p2 > 1 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 4 || i.p1 > 3 || i.p2 > 1 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn twn_witness_inputs() -> Vec<TwnInput> {
    let mut v = Vec::new();
    for p0 in 0..5u32 { v.push(TwnInput::new(0, p0, 1, 0, 0)); }
    for p0 in 0..5u32 { v.push(TwnInput::new(1, p0, 1, 0, 0)); }
    for p0 in 0..5u32 { v.push(TwnInput::new(2, p0, 2, 0, 0)); }
    for p0 in 0..4u32 { v.push(TwnInput::new(3, p0, 0, 0, 0)); v.push(TwnInput::new(3, p0, 1, 0, 0)); }
    for p0 in 0..6u32 { v.push(TwnInput::new(4, p0, 2, 0, 0)); }
    for p0 in 0..3u32 { v.push(TwnInput::new(4, p0, 0, 0, 0)); v.push(TwnInput::new(4, p0, 1, 0, 0)); }
    for p0 in 0..5u32 { v.push(TwnInput::new(5, p0, 2, 0, 0)); v.push(TwnInput::new(5, p0, 2, 1, 0)); }
    for p0 in 0..6u32 { v.push(TwnInput::new(6, p0, 0, 0, 0)); }
    v
}
fn twn_input(g: &mut Source) -> TwnInput {
    let k = g.int(0u32..7) as u8;
    match k {
        0 | 1 => TwnInput::new(k, g.int(0u32..=4), g.int(0u32..=3), 0, 0),
        2 => TwnInput::new(k, g.int(0u32..=4), g.int(0u32..=5), 0, 0),
        3 => TwnInput::new(k, g.int(0u32..=3), g.int(0u32..=1), 0, 0),
        4 => TwnInput::new(k, g.int(0u32..=5), g.int(0u32..=3), g.int(0u32..=1), 0),
        5 => TwnInput::new(k, g.int(0u32..=4), g.int(0u32..=3), g.int(0u32..=1), 0),
        _ => TwnInput::new(k, g.int(0u32..=5), 0, 0, 0),
    }
}
fn gen_twn(g: &mut Source) -> TwnCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = twn_witness_inputs(); } else {
        let n = g.int(1u32..=TWN_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(twn_input(g)); }
    }
    inputs.truncate(TWN_MAX_INPUTS);
    let c = TwnCase { inputs };
    if c.in_support() { c } else { TwnCase { inputs: twn_witness_inputs() } }
}
fn shrink_twn(c: &TwnCase, visitor: &mut dyn FnMut(TwnCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: TwnCase, visitor: &mut dyn FnMut(TwnCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_twn(c: &TwnCase, g: &mut Source) -> TwnCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = twn_input(g); }
    else if m.inputs.len() < TWN_MAX_INPUTS { m.inputs.push(twn_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn twn_gen() -> impl ephyra::Gen<Value = TwnCase> { gen_twn.with_shrink(shrink_twn).with_mutate(mutate_twn).boxed() }
pub fn twn_shrink_candidates(c: &TwnCase) -> Vec<TwnCase> { let mut v = Vec::new(); let _ = shrink_twn(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const CST_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CstInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl CstInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CstCase { pub inputs: Vec<CstInput> }
impl CstCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > CST_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 4 || i.p1 > 1 || i.p2 > 1 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 7 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 4 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 4 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 3 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                7 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn cst_witness_inputs() -> Vec<CstInput> {
    let mut v = Vec::new();
    for p0 in 0..5u32 { for p1 in 0..2u32 { for p2 in 0..2u32 { v.push(CstInput::new(0, p0, p1, p2, 0)); } } }
    for p0 in 0..8u32 { v.push(CstInput::new(1, p0, 0, 0, 0)); }
    for p0 in 0..5u32 { v.push(CstInput::new(2, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { v.push(CstInput::new(3, p0, 0, 0, 0)); }
    for p0 in 0..5u32 { v.push(CstInput::new(4, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { for p1 in 0..3u32 { v.push(CstInput::new(5, p0, p1, 0, 0)); } }
    for p0 in 0..4u32 { v.push(CstInput::new(6, p0, 0, 0, 0)); }
    for p0 in 0..6u32 { v.push(CstInput::new(7, p0, 0, 0, 0)); }
    v
}
fn cst_input(g: &mut Source) -> CstInput {
    let k = g.int(0u32..8) as u8;
    match k {
        0 => CstInput::new(k, g.int(0u32..=4), g.int(0u32..=1), g.int(0u32..=1), 0),
        1 => CstInput::new(k, g.int(0u32..=7), 0, 0, 0),
        2 | 4 => CstInput::new(k, g.int(0u32..=4), 0, 0, 0),
        3 | 6 => CstInput::new(k, g.int(0u32..=3), 0, 0, 0),
        5 => CstInput::new(k, g.int(0u32..=3), g.int(0u32..=2), 0, 0),
        _ => CstInput::new(k, g.int(0u32..=5), 0, 0, 0),
    }
}
fn gen_cst(g: &mut Source) -> CstCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = cst_witness_inputs(); } else {
        let n = g.int(1u32..=CST_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(cst_input(g)); }
    }
    inputs.truncate(CST_MAX_INPUTS);
    let c = CstCase { inputs };
    if c.in_support() { c } else { CstCase { inputs: cst_witness_inputs() } }
}
fn shrink_cst(c: &CstCase, visitor: &mut dyn FnMut(CstCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: CstCase, visitor: &mut dyn FnMut(CstCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_cst(c: &CstCase, g: &mut Source) -> CstCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = cst_input(g); }
    else if m.inputs.len() < CST_MAX_INPUTS { m.inputs.push(cst_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn cst_gen() -> impl ephyra::Gen<Value = CstCase> { gen_cst.with_shrink(shrink_cst).with_mutate(mutate_cst).boxed() }
pub fn cst_shrink_candidates(c: &CstCase) -> Vec<CstCase> { let mut v = Vec::new(); let _ = shrink_cst(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const ELB_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ElbInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl ElbInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ElbCase { pub inputs: Vec<ElbInput> }
impl ElbCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > ELB_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 5 || i.p1 > 5 || i.p2 > 5 || i.p3 > 1 { return false; } }
                1 => { if i.p0 > 2 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 5 || i.p1 > 5 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn elb_witness_inputs() -> Vec<ElbInput> {
    let mut v = Vec::new();
    for p0 in 0..6u32 { for p1 in 0..6u32 { v.push(ElbInput::new(0, p0, p1, 0, 1)); } }
    v.push(ElbInput::new(0, 3, 3, 0, 0));
    v.push(ElbInput::new(0, 0, 0, 1, 0));
    v.push(ElbInput::new(0, 0, 0, 2, 0));
    v.push(ElbInput::new(0, 0, 0, 3, 0));
    v.push(ElbInput::new(0, 0, 0, 4, 1));
    v.push(ElbInput::new(0, 2, 2, 5, 0));
    v.push(ElbInput::new(0, 5, 5, 1, 0));
    v.push(ElbInput::new(0, 1, 1, 4, 0));
    for p0 in 0..3u32 { for p1 in 0..3u32 { v.push(ElbInput::new(1, p0, p1, 0, 0)); } }
    for p0 in 0..6u32 { v.push(ElbInput::new(2, p0, 0, 0, 0)); }
    for p0 in 0..6u32 { for p1 in [0u32, 2, 5] { v.push(ElbInput::new(3, p0, p1, 0, 0)); } }
    v
}
fn elb_input(g: &mut Source) -> ElbInput {
    let k = g.int(0u32..4) as u8;
    match k {
        0 => ElbInput::new(k, g.int(0u32..=5), g.int(0u32..=5), g.int(0u32..=5), g.int(0u32..=1)),
        1 => ElbInput::new(k, g.int(0u32..=2), g.int(0u32..=2), 0, 0),
        2 => ElbInput::new(k, g.int(0u32..=5), 0, 0, 0),
        _ => ElbInput::new(k, g.int(0u32..=5), g.int(0u32..=5), 0, 0),
    }
}
fn gen_elb(g: &mut Source) -> ElbCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = elb_witness_inputs(); } else {
        let n = g.int(1u32..=ELB_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(elb_input(g)); }
    }
    inputs.truncate(ELB_MAX_INPUTS);
    let c = ElbCase { inputs };
    if c.in_support() { c } else { ElbCase { inputs: elb_witness_inputs() } }
}
fn shrink_elb(c: &ElbCase, visitor: &mut dyn FnMut(ElbCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: ElbCase, visitor: &mut dyn FnMut(ElbCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_elb(c: &ElbCase, g: &mut Source) -> ElbCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = elb_input(g); }
    else if m.inputs.len() < ELB_MAX_INPUTS { m.inputs.push(elb_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn elb_gen() -> impl ephyra::Gen<Value = ElbCase> { gen_elb.with_shrink(shrink_elb).with_mutate(mutate_elb).boxed() }
pub fn elb_shrink_candidates(c: &ElbCase) -> Vec<ElbCase> { let mut v = Vec::new(); let _ = shrink_elb(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const PI0_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Pi0Input { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl Pi0Input { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Pi0Case { pub inputs: Vec<Pi0Input> }
impl Pi0Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > PI0_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 1 || i.p1 > 2 || i.p2 > 2 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 3 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 15 || i.p1 > 15 || i.p2 > 1 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn pi0_witness_inputs() -> Vec<Pi0Input> {
    let mut v = Vec::new();
    for end in 0..2u32 { for m in 0..3u32 { for s in 0..3u32 { v.push(Pi0Input::new(0, end, m, s, 0)); } } }
    for free in 0..4u32 { for end in 0..2u32 { v.push(Pi0Input::new(1, free, end, 0, 0)); } }
    for mb in [0u32, 1, 3, 15, 5] { for sb in [0u32, 2] { for e in 0..2u32 { v.push(Pi0Input::new(2, mb, sb, e, 0)); } } }
    for p0 in 0..6u32 { v.push(Pi0Input::new(3, p0, 0, 0, 0)); }
    v
}
fn pi0_input(g: &mut Source) -> Pi0Input {
    let k = g.int(0u32..4) as u8;
    match k {
        0 => Pi0Input::new(k, g.int(0u32..=1), g.int(0u32..=2), g.int(0u32..=2), 0),
        1 => Pi0Input::new(k, g.int(0u32..=3), g.int(0u32..=1), 0, 0),
        2 => Pi0Input::new(k, g.int(0u32..=15), g.int(0u32..=15), g.int(0u32..=1), 0),
        _ => Pi0Input::new(k, g.int(0u32..=5), 0, 0, 0),
    }
}
fn gen_pi0(g: &mut Source) -> Pi0Case {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = pi0_witness_inputs(); } else {
        let n = g.int(1u32..=PI0_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(pi0_input(g)); }
    }
    inputs.truncate(PI0_MAX_INPUTS);
    let c = Pi0Case { inputs };
    if c.in_support() { c } else { Pi0Case { inputs: pi0_witness_inputs() } }
}
fn shrink_pi0(c: &Pi0Case, visitor: &mut dyn FnMut(Pi0Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: Pi0Case, visitor: &mut dyn FnMut(Pi0Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_pi0(c: &Pi0Case, g: &mut Source) -> Pi0Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = pi0_input(g); }
    else if m.inputs.len() < PI0_MAX_INPUTS { m.inputs.push(pi0_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn pi0_gen() -> impl ephyra::Gen<Value = Pi0Case> { gen_pi0.with_shrink(shrink_pi0).with_mutate(mutate_pi0).boxed() }
pub fn pi0_shrink_candidates(c: &Pi0Case) -> Vec<Pi0Case> { let mut v = Vec::new(); let _ = shrink_pi0(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const HNW_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HnwInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl HnwInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct HnwCase { pub inputs: Vec<HnwInput> }
impl HnwCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > HNW_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 1 || i.p1 > 3 || i.p2 > 3 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 2 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 2 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 2 || i.p1 != 0 || i.p2 > 2 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                7 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                8 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                9 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                10 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                11 => { if i.p0 > 1 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn hnw_witness_inputs() -> Vec<HnwInput> {
    let mut v = Vec::new();
    for tool in 0..2u32 { for p1 in 0..4u32 { for p2 in [0u32, 2] { v.push(HnwInput::new(0, tool, p1, p2, 0)); } } }
    for p0 in 0..3u32 { for p1 in 0..3u32 { v.push(HnwInput::new(1, p0, p1, 0, 0)); v.push(HnwInput::new(2, p0, p1, 0, 0)); } }
    for p0 in 0..4u32 { v.push(HnwInput::new(3, p0, 0, 0, 0)); }
    for p0 in 0..3u32 { for p2 in 0..3u32 { v.push(HnwInput::new(4, p0, 0, p2, 0)); } }
    for p0 in 0..4u32 { v.push(HnwInput::new(5, p0, 0, 0, 0)); v.push(HnwInput::new(6, p0, 0, 0, 0)); v.push(HnwInput::new(9, p0, 0, 0, 0)); v.push(HnwInput::new(10, p0, 0, 0, 0)); }
    for p0 in 0..3u32 { v.push(HnwInput::new(7, p0, 0, 0, 0)); v.push(HnwInput::new(8, p0, 0, 0, 0)); }
    for p0 in 0..2u32 { v.push(HnwInput::new(11, p0, 0, 0, 0)); }
    v
}
fn hnw_input(g: &mut Source) -> HnwInput {
    let k = g.int(0u32..12) as u8;
    match k {
        0 => HnwInput::new(k, g.int(0u32..=1), g.int(0u32..=3), g.int(0u32..=3), 0),
        1 | 2 => HnwInput::new(k, g.int(0u32..=2), g.int(0u32..=2), 0, 0),
        3 | 5 | 6 | 9 | 10 => HnwInput::new(k, g.int(0u32..=3), 0, 0, 0),
        4 => HnwInput::new(k, g.int(0u32..=2), 0, g.int(0u32..=2), 0),
        7 | 8 => HnwInput::new(k, g.int(0u32..=2), 0, 0, 0),
        _ => HnwInput::new(k, g.int(0u32..=1), 0, 0, 0),
    }
}
fn gen_hnw(g: &mut Source) -> HnwCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = hnw_witness_inputs(); } else {
        let n = g.int(1u32..=HNW_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(hnw_input(g)); }
    }
    inputs.truncate(HNW_MAX_INPUTS);
    let c = HnwCase { inputs };
    if c.in_support() { c } else { HnwCase { inputs: hnw_witness_inputs() } }
}
fn shrink_hnw(c: &HnwCase, visitor: &mut dyn FnMut(HnwCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: HnwCase, visitor: &mut dyn FnMut(HnwCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_hnw(c: &HnwCase, g: &mut Source) -> HnwCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = hnw_input(g); }
    else if m.inputs.len() < HNW_MAX_INPUTS { m.inputs.push(hnw_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn hnw_gen() -> impl ephyra::Gen<Value = HnwCase> { gen_hnw.with_shrink(shrink_hnw).with_mutate(mutate_hnw).boxed() }
pub fn hnw_shrink_candidates(c: &HnwCase) -> Vec<HnwCase> { let mut v = Vec::new(); let _ = shrink_hnw(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const GFR_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct GfrInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl GfrInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct GfrCase { pub inputs: Vec<GfrInput> }
impl GfrCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > GFR_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 7 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 4 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 4 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 4 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                7 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                8 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                9 => { if i.p0 > 4 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn gfr_witness_inputs() -> Vec<GfrInput> {
    let mut v = Vec::new();
    for p0 in 0..8u32 { v.push(GfrInput::new(0, p0, 0, 0, 0)); }
    for p0 in 0..5u32 { v.push(GfrInput::new(1, p0, 0, 0, 0)); v.push(GfrInput::new(2, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { v.push(GfrInput::new(3, p0, 0, 0, 0)); v.push(GfrInput::new(5, p0, 0, 0, 0)); v.push(GfrInput::new(7, p0, 0, 0, 0)); }
    for p0 in 0..5u32 { for p1 in 0..2u32 { v.push(GfrInput::new(4, p0, p1, 0, 0)); } }
    for p0 in 0..3u32 { v.push(GfrInput::new(6, p0, 0, 0, 0)); v.push(GfrInput::new(8, p0, 0, 0, 0)); }
    for p0 in 0..5u32 { v.push(GfrInput::new(9, p0, 0, 0, 0)); }
    v
}
fn gfr_input(g: &mut Source) -> GfrInput {
    let k = g.int(0u32..10) as u8;
    match k {
        0 | 9 => GfrInput::new(k, g.int(0u32..=7), 0, 0, 0),
        1 | 2 => GfrInput::new(k, g.int(0u32..=4), 0, 0, 0),
        3 | 5 | 7 => GfrInput::new(k, g.int(0u32..=3), 0, 0, 0),
        4 => GfrInput::new(k, g.int(0u32..=4), g.int(0u32..=1), 0, 0),
        6 | 8 => GfrInput::new(k, g.int(0u32..=2), 0, 0, 0),
        _ => GfrInput::new(k, 0, 0, 0, 0),
    }
}
fn gen_gfr(g: &mut Source) -> GfrCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = gfr_witness_inputs(); } else {
        let n = g.int(1u32..=GFR_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(gfr_input(g)); }
    }
    inputs.truncate(GFR_MAX_INPUTS);
    let c = GfrCase { inputs };
    if c.in_support() { c } else { GfrCase { inputs: gfr_witness_inputs() } }
}
fn shrink_gfr(c: &GfrCase, visitor: &mut dyn FnMut(GfrCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: GfrCase, visitor: &mut dyn FnMut(GfrCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_gfr(c: &GfrCase, g: &mut Source) -> GfrCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = gfr_input(g); }
    else if m.inputs.len() < GFR_MAX_INPUTS { m.inputs.push(gfr_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn gfr_gen() -> impl ephyra::Gen<Value = GfrCase> { gen_gfr.with_shrink(shrink_gfr).with_mutate(mutate_gfr).boxed() }
pub fn gfr_shrink_candidates(c: &GfrCase) -> Vec<GfrCase> { let mut v = Vec::new(); let _ = shrink_gfr(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const W13_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct W13Input { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl W13Input { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct W13Case { pub inputs: Vec<W13Input> }
impl W13Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > W13_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 4 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 4 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 1 || i.p1 > 2 || i.p2 > 1 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 2 || i.p1 > 2 || i.p2 > 1 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 1 || i.p1 > 1 || i.p2 > 1 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 1 || i.p1 > 1 || i.p2 > 1 || i.p3 != 0 { return false; } }
                7 => { if i.p0 > 2 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                8 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                9 => { if i.p0 > 1 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                10 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn w13_witness_inputs() -> Vec<W13Input> {
    let mut v = Vec::new();
    for p0 in 0..5u32 { v.push(W13Input::new(0, p0, 0, 0, 0)); v.push(W13Input::new(1, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { v.push(W13Input::new(2, p0, 0, 0, 0)); }
    for p0 in 0..2u32 { for p1 in 0..3u32 { for p2 in 0..2u32 { v.push(W13Input::new(3, p0, p1, p2, 0)); } } }
    for p0 in 0..3u32 { for p1 in 0..3u32 { for p2 in 0..2u32 { v.push(W13Input::new(4, p0, p1, p2, 0)); } } }
    for p0 in 0..2u32 { for p1 in 0..2u32 { for p2 in 0..2u32 { v.push(W13Input::new(5, p0, p1, p2, 0)); v.push(W13Input::new(6, p0, p1, p2, 0)); } } }
    for p0 in 0..3u32 { for p1 in 0..3u32 { v.push(W13Input::new(7, p0, p1, 0, 0)); } }
    for p0 in 0..3u32 { v.push(W13Input::new(8, p0, 0, 0, 0)); }
    for p0 in 0..2u32 { v.push(W13Input::new(9, p0, 0, 0, 0)); }
    for p0 in 0..3u32 { v.push(W13Input::new(10, p0, 0, 0, 0)); }
    v
}
fn w13_input(g: &mut Source) -> W13Input {
    let k = g.int(0u32..11) as u8;
    match k {
        0 | 1 => W13Input::new(k, g.int(0u32..=4), 0, 0, 0),
        2 => W13Input::new(k, g.int(0u32..=3), 0, 0, 0),
        3 => W13Input::new(k, g.int(0u32..=1), g.int(0u32..=2), g.int(0u32..=1), 0),
        4 => W13Input::new(k, g.int(0u32..=2), g.int(0u32..=2), g.int(0u32..=1), 0),
        5 | 6 => W13Input::new(k, g.int(0u32..=1), g.int(0u32..=1), g.int(0u32..=1), 0),
        7 => W13Input::new(k, g.int(0u32..=2), g.int(0u32..=2), 0, 0),
        8 | 10 => W13Input::new(k, g.int(0u32..=2), 0, 0, 0),
        _ => W13Input::new(k, g.int(0u32..=1), 0, 0, 0),
    }
}
fn gen_w13(g: &mut Source) -> W13Case {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = w13_witness_inputs(); } else {
        let n = g.int(1u32..=W13_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(w13_input(g)); }
    }
    inputs.truncate(W13_MAX_INPUTS);
    let c = W13Case { inputs };
    if c.in_support() { c } else { W13Case { inputs: w13_witness_inputs() } }
}
fn shrink_w13(c: &W13Case, visitor: &mut dyn FnMut(W13Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: W13Case, visitor: &mut dyn FnMut(W13Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_w13(c: &W13Case, g: &mut Source) -> W13Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = w13_input(g); }
    else if m.inputs.len() < W13_MAX_INPUTS { m.inputs.push(w13_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn w13_gen() -> impl ephyra::Gen<Value = W13Case> { gen_w13.with_shrink(shrink_w13).with_mutate(mutate_w13).boxed() }
pub fn w13_shrink_candidates(c: &W13Case) -> Vec<W13Case> { let mut v = Vec::new(); let _ = shrink_w13(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const W14_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct W14Input { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl W14Input { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct W14Case { pub inputs: Vec<W14Input> }
impl W14Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > W14_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 1 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 != 0 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 3 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 2 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 1 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 2 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                7 => { if i.p0 != 0 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                8 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                9 => { if i.p0 > 1 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                10 => { if i.p0 > 2 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                11 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn w14_witness_inputs() -> Vec<W14Input> {
    let mut v = Vec::new();
    for p0 in 0..2u32 { v.push(W14Input::new(0, p0, 0, 0, 0)); }
    v.push(W14Input::new(1, 0, 0, 0, 0));
    for p0 in 0..4u32 { for p1 in 0..3u32 { v.push(W14Input::new(2, p0, p1, 0, 0)); } }
    for p0 in 0..3u32 { for p1 in 0..3u32 { v.push(W14Input::new(3, p0, p1, 0, 0)); } }
    for p0 in 0..4u32 { v.push(W14Input::new(4, p0, 0, 0, 0)); }
    for p0 in 0..2u32 { for p1 in 0..2u32 { v.push(W14Input::new(5, p0, p1, 0, 0)); } }
    for p0 in 0..3u32 { for p1 in 0..3u32 { v.push(W14Input::new(6, p0, p1, 0, 0)); } }
    v.push(W14Input::new(7, 0, 0, 0, 0));
    for p0 in 0..4u32 { v.push(W14Input::new(8, p0, 0, 0, 0)); }
    for p0 in 0..2u32 { for p1 in 0..3u32 { v.push(W14Input::new(9, p0, p1, 0, 0)); } }
    for p0 in 0..3u32 { for p1 in 0..3u32 { v.push(W14Input::new(10, p0, p1, 0, 0)); } }
    for p0 in 0..3u32 { v.push(W14Input::new(11, p0, 0, 0, 0)); }
    v
}
fn w14_input(g: &mut Source) -> W14Input {
    let k = g.int(0u32..12) as u8;
    match k {
        0 => W14Input::new(k, g.int(0u32..=1), 0, 0, 0),
        1 | 7 => W14Input::new(k, 0, 0, 0, 0),
        2 => W14Input::new(k, g.int(0u32..=3), g.int(0u32..=2), 0, 0),
        3 => W14Input::new(k, g.int(0u32..=2), g.int(0u32..=2), 0, 0),
        4 | 8 => W14Input::new(k, g.int(0u32..=3), 0, 0, 0),
        5 => W14Input::new(k, g.int(0u32..=1), g.int(0u32..=1), 0, 0),
        6 | 10 => W14Input::new(k, g.int(0u32..=2), g.int(0u32..=2), 0, 0),
        9 => W14Input::new(k, g.int(0u32..=1), g.int(0u32..=2), 0, 0),
        _ => W14Input::new(k, g.int(0u32..=2), 0, 0, 0),
    }
}
fn gen_w14(g: &mut Source) -> W14Case {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = w14_witness_inputs(); } else {
        let n = g.int(1u32..=W14_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(w14_input(g)); }
    }
    inputs.truncate(W14_MAX_INPUTS);
    let c = W14Case { inputs };
    if c.in_support() { c } else { W14Case { inputs: w14_witness_inputs() } }
}
fn shrink_w14(c: &W14Case, visitor: &mut dyn FnMut(W14Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: W14Case, visitor: &mut dyn FnMut(W14Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_w14(c: &W14Case, g: &mut Source) -> W14Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = w14_input(g); }
    else if m.inputs.len() < W14_MAX_INPUTS { m.inputs.push(w14_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn w14_gen() -> impl ephyra::Gen<Value = W14Case> { gen_w14.with_shrink(shrink_w14).with_mutate(mutate_w14).boxed() }
pub fn w14_shrink_candidates(c: &W14Case) -> Vec<W14Case> { let mut v = Vec::new(); let _ = shrink_w14(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const W15_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct W15Input { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl W15Input { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct W15Case { pub inputs: Vec<W15Input> }
impl W15Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > W15_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 != 0 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 != 0 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 2 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 2 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                7 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                8 => { if i.p0 != 0 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                9 => { if i.p0 != 0 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                10 => { if i.p0 != 0 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                11 => { if i.p0 > 1 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn w15_witness_inputs() -> Vec<W15Input> {
    let mut v = Vec::new();
    v.push(W15Input::new(0, 0, 0, 0, 0));
    v.push(W15Input::new(1, 0, 0, 0, 0));
    for p0 in 0..3u32 { v.push(W15Input::new(2, p0, 0, 0, 0)); v.push(W15Input::new(3, p0, 0, 0, 0)); v.push(W15Input::new(4, p0, 0, 0, 0)); v.push(W15Input::new(7, p0, 0, 0, 0)); }
    for p0 in 0..3u32 { for p1 in 0..3u32 { v.push(W15Input::new(5, p0, p1, 0, 0)); v.push(W15Input::new(6, p0, p1, 0, 0)); } }
    v.push(W15Input::new(8, 0, 0, 0, 0));
    v.push(W15Input::new(9, 0, 0, 0, 0));
    v.push(W15Input::new(10, 0, 0, 0, 0));
    for p0 in 0..2u32 { v.push(W15Input::new(11, p0, 0, 0, 0)); }
    v
}
fn w15_input(g: &mut Source) -> W15Input {
    let k = g.int(0u32..12) as u8;
    match k {
        0 | 1 | 8 | 9 | 10 => W15Input::new(k, 0, 0, 0, 0),
        2 | 3 | 4 | 7 => W15Input::new(k, g.int(0u32..=2), 0, 0, 0),
        5 | 6 => W15Input::new(k, g.int(0u32..=2), g.int(0u32..=2), 0, 0),
        _ => W15Input::new(k, g.int(0u32..=1), 0, 0, 0),
    }
}
fn gen_w15(g: &mut Source) -> W15Case {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = w15_witness_inputs(); } else {
        let n = g.int(1u32..=W15_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(w15_input(g)); }
    }
    inputs.truncate(W15_MAX_INPUTS);
    let c = W15Case { inputs };
    if c.in_support() { c } else { W15Case { inputs: w15_witness_inputs() } }
}
fn shrink_w15(c: &W15Case, visitor: &mut dyn FnMut(W15Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: W15Case, visitor: &mut dyn FnMut(W15Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_w15(c: &W15Case, g: &mut Source) -> W15Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = w15_input(g); }
    else if m.inputs.len() < W15_MAX_INPUTS { m.inputs.push(w15_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn w15_gen() -> impl ephyra::Gen<Value = W15Case> { gen_w15.with_shrink(shrink_w15).with_mutate(mutate_w15).boxed() }
pub fn w15_shrink_candidates(c: &W15Case) -> Vec<W15Case> { let mut v = Vec::new(); let _ = shrink_w15(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const W16_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct W16Input { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl W16Input { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct W16Case { pub inputs: Vec<W16Input> }
impl W16Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > W16_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 != 0 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 2 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 1 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 != 0 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 2 || i.p1 > 2 || i.p2 != 0 || i.p3 != 0 { return false; } }
                6 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                7 => { if i.p0 > 2 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                8 => { if i.p0 > 2 || i.p1 > 2 || i.p2 > 2 || i.p3 != 0 { return false; } }
                9 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                10 => { if i.p0 > 1 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn w16_witness_inputs() -> Vec<W16Input> {
    let mut v = Vec::new();
    v.push(W16Input::new(0, 0, 0, 0, 0));
    for p0 in 0..3u32 { for p1 in 0..3u32 { v.push(W16Input::new(1, p0, p1, 0, 0)); v.push(W16Input::new(5, p0, p1, 0, 0)); } }
    for p0 in 0..2u32 { for p1 in 0..3u32 { v.push(W16Input::new(2, p0, p1, 0, 0)); } }
    for p0 in 0..3u32 { v.push(W16Input::new(3, p0, 0, 0, 0)); v.push(W16Input::new(6, p0, 0, 0, 0)); v.push(W16Input::new(7, p0, 0, 0, 0)); }
    v.push(W16Input::new(4, 0, 0, 0, 0));
    for p0 in 0..3u32 { for p1 in 0..3u32 { v.push(W16Input::new(8, p0, p1, p0, 0)); } }
    for p0 in 0..4u32 { v.push(W16Input::new(9, p0, 0, 0, 0)); }
    for p0 in 0..2u32 { v.push(W16Input::new(10, p0, 0, 0, 0)); }
    v
}
fn w16_input(g: &mut Source) -> W16Input {
    let k = g.int(0u32..11) as u8;
    match k {
        0 | 4 => W16Input::new(k, 0, 0, 0, 0),
        1 | 5 => W16Input::new(k, g.int(0u32..=2), g.int(0u32..=2), 0, 0),
        2 => W16Input::new(k, g.int(0u32..=1), g.int(0u32..=2), 0, 0),
        3 | 6 | 7 => W16Input::new(k, g.int(0u32..=2), 0, 0, 0),
        8 => W16Input::new(k, g.int(0u32..=2), g.int(0u32..=2), g.int(0u32..=2), 0),
        9 => W16Input::new(k, g.int(0u32..=3), 0, 0, 0),
        _ => W16Input::new(k, g.int(0u32..=1), 0, 0, 0),
    }
}
fn gen_w16(g: &mut Source) -> W16Case {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = w16_witness_inputs(); } else {
        let n = g.int(1u32..=W16_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(w16_input(g)); }
    }
    inputs.truncate(W16_MAX_INPUTS);
    let c = W16Case { inputs };
    if c.in_support() { c } else { W16Case { inputs: w16_witness_inputs() } }
}
fn shrink_w16(c: &W16Case, visitor: &mut dyn FnMut(W16Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: W16Case, visitor: &mut dyn FnMut(W16Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_w16(c: &W16Case, g: &mut Source) -> W16Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = w16_input(g); }
    else if m.inputs.len() < W16_MAX_INPUTS { m.inputs.push(w16_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn w16_gen() -> impl ephyra::Gen<Value = W16Case> { gen_w16.with_shrink(shrink_w16).with_mutate(mutate_w16).boxed() }
pub fn w16_shrink_candidates(c: &W16Case) -> Vec<W16Case> { let mut v = Vec::new(); let _ = shrink_w16(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const MPE_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MpeInput { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl MpeInput { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MpeCase { pub inputs: Vec<MpeInput> }
impl MpeCase {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > MPE_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 2 || i.p1 > 3 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 2 || i.p1 > 3 || i.p2 > 2 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 1 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn mpe_witness_inputs() -> Vec<MpeInput> {
    let mut v = Vec::new();
    for p0 in 0..3u32 { for p1 in 0..4u32 { v.push(MpeInput::new(0, p0, p1, 0, 0)); } }
    for p1 in 1..4u32 { for p2 in 0..3u32 { v.push(MpeInput::new(1, 0, p1, p2, 0)); } }
    for p2 in 0..3u32 { v.push(MpeInput::new(1, 1, 2, p2, 0)); }
    for p0 in 0..6u32 { v.push(MpeInput::new(2, p0, 0, 0, 0)); }
    for p0 in 0..2u32 { v.push(MpeInput::new(3, p0, 0, 0, 0)); }
    v
}
fn mpe_input(g: &mut Source) -> MpeInput {
    let k = g.int(0u32..4) as u8;
    match k {
        0 => MpeInput::new(k, g.int(0u32..=2), g.int(0u32..=3), 0, 0),
        1 => MpeInput::new(k, g.int(0u32..=2), g.int(0u32..=3), g.int(0u32..=2), 0),
        2 => MpeInput::new(k, g.int(0u32..=5), 0, 0, 0),
        _ => MpeInput::new(k, g.int(0u32..=1), 0, 0, 0),
    }
}
fn gen_mpe(g: &mut Source) -> MpeCase {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = mpe_witness_inputs(); } else {
        let n = g.int(1u32..=MPE_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(mpe_input(g)); }
    }
    inputs.truncate(MPE_MAX_INPUTS);
    let c = MpeCase { inputs };
    if c.in_support() { c } else { MpeCase { inputs: mpe_witness_inputs() } }
}
fn shrink_mpe(c: &MpeCase, visitor: &mut dyn FnMut(MpeCase) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: MpeCase, visitor: &mut dyn FnMut(MpeCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_mpe(c: &MpeCase, g: &mut Source) -> MpeCase {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = mpe_input(g); }
    else if m.inputs.len() < MPE_MAX_INPUTS { m.inputs.push(mpe_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn mpe_gen() -> impl ephyra::Gen<Value = MpeCase> { gen_mpe.with_shrink(shrink_mpe).with_mutate(mutate_mpe).boxed() }
pub fn mpe_shrink_candidates(c: &MpeCase) -> Vec<MpeCase> { let mut v = Vec::new(); let _ = shrink_mpe(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const W17_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct W17Input { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl W17Input { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct W17Case { pub inputs: Vec<W17Input> }
impl W17Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > W17_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                1 => { if i.p0 != 0 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 5 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 1 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn w17_witness_inputs() -> Vec<W17Input> {
    let mut v = Vec::new();
    for p0 in 0..6u32 { v.push(W17Input::new(0, p0, 0, 0, 0)); v.push(W17Input::new(2, p0, 0, 0, 0)); }
    v.push(W17Input::new(1, 0, 0, 0, 0));
    for p0 in 0..2u32 { v.push(W17Input::new(3, p0, 0, 0, 0)); }
    v
}
fn w17_input(g: &mut Source) -> W17Input {
    let k = g.int(0u32..4) as u8;
    match k {
        0 | 2 => W17Input::new(k, g.int(0u32..=5), 0, 0, 0),
        1 => W17Input::new(k, 0, 0, 0, 0),
        _ => W17Input::new(k, g.int(0u32..=1), 0, 0, 0),
    }
}
fn gen_w17(g: &mut Source) -> W17Case {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = w17_witness_inputs(); } else {
        let n = g.int(1u32..=W17_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(w17_input(g)); }
    }
    inputs.truncate(W17_MAX_INPUTS);
    let c = W17Case { inputs };
    if c.in_support() { c } else { W17Case { inputs: w17_witness_inputs() } }
}
fn shrink_w17(c: &W17Case, visitor: &mut dyn FnMut(W17Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: W17Case, visitor: &mut dyn FnMut(W17Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_w17(c: &W17Case, g: &mut Source) -> W17Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = w17_input(g); }
    else if m.inputs.len() < W17_MAX_INPUTS { m.inputs.push(w17_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn w17_gen() -> impl ephyra::Gen<Value = W17Case> { gen_w17.with_shrink(shrink_w17).with_mutate(mutate_w17).boxed() }
pub fn w17_shrink_candidates(c: &W17Case) -> Vec<W17Case> { let mut v = Vec::new(); let _ = shrink_w17(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }

pub const BS4_MAX_INPUTS: usize = 96;
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Bs4Input { pub kind: u8, pub p0: u32, pub p1: u32, pub p2: u32, pub p3: u32 }
impl Bs4Input { fn new(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> Self { Self { kind, p0, p1, p2, p3 } } }
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Bs4Case { pub inputs: Vec<Bs4Input> }
impl Bs4Case {
    pub fn in_support(&self) -> bool {
        if self.inputs.is_empty() || self.inputs.len() > BS4_MAX_INPUTS { return false; }
        for i in &self.inputs {
            match i.kind {
                0 => { if i.p0 > 4 || i.p1 > 2 || i.p2 > 1 || i.p3 != 0 { return false; } }
                1 => { if i.p0 > 1 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                2 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                3 => { if i.p0 > 3 || i.p1 > 1 || i.p2 != 0 || i.p3 != 0 { return false; } }
                4 => { if i.p0 > 3 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                5 => { if i.p0 > 1 || i.p1 != 0 || i.p2 != 0 || i.p3 != 0 { return false; } }
                _ => return false,
            }
        }
        true
    }
    pub fn size(&self) -> u64 { self.inputs.len() as u64 * 2 + self.inputs.iter().map(|i| 1 + i.p0 as u64 + i.p1 as u64).sum::<u64>() }
}
pub fn bs4_witness_inputs() -> Vec<Bs4Input> {
    let mut v = Vec::new();
    for p0 in 0..5u32 { for p1 in 0..3u32 { for p2 in 0..2u32 { v.push(Bs4Input::new(0, p0, p1, p2, 0)); } } }
    for p0 in 0..2u32 { for p1 in 0..2u32 { v.push(Bs4Input::new(1, p0, p1, 0, 0)); } }
    for p0 in 0..4u32 { v.push(Bs4Input::new(2, p0, 0, 0, 0)); }
    for p0 in 0..4u32 { for p1 in 0..2u32 { v.push(Bs4Input::new(3, p0, p1, 0, 0)); } }
    for p0 in 0..4u32 { v.push(Bs4Input::new(4, p0, 0, 0, 0)); }
    for p0 in 0..2u32 { v.push(Bs4Input::new(5, p0, 0, 0, 0)); }
    v
}
fn bs4_input(g: &mut Source) -> Bs4Input {
    let k = g.int(0u32..6) as u8;
    match k {
        0 => Bs4Input::new(k, g.int(0u32..=4), g.int(0u32..=2), g.int(0u32..=1), 0),
        1 => Bs4Input::new(k, g.int(0u32..=1), g.int(0u32..=1), 0, 0),
        2 | 4 => Bs4Input::new(k, g.int(0u32..=3), 0, 0, 0),
        3 => Bs4Input::new(k, g.int(0u32..=3), g.int(0u32..=1), 0, 0),
        _ => Bs4Input::new(k, g.int(0u32..=1), 0, 0, 0),
    }
}
fn gen_bs4(g: &mut Source) -> Bs4Case {
    let mut inputs = Vec::new();
    if g.int(0u32..4) == 0 { inputs = bs4_witness_inputs(); } else {
        let n = g.int(1u32..=BS4_MAX_INPUTS as u32);
        for _ in 0..n { inputs.push(bs4_input(g)); }
    }
    inputs.truncate(BS4_MAX_INPUTS);
    let c = Bs4Case { inputs };
    if c.in_support() { c } else { Bs4Case { inputs: bs4_witness_inputs() } }
}
fn shrink_bs4(c: &Bs4Case, visitor: &mut dyn FnMut(Bs4Case) -> ControlFlow<()>) -> ControlFlow<()> {
    let emit = |cand: Bs4Case, visitor: &mut dyn FnMut(Bs4Case) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand != *c && cand.in_support() && cand.size() < c.size() { return visitor(cand); }
        ControlFlow::Continue(())
    };
    if c.inputs.len() > 1 { for idx in 0..c.inputs.len() { let mut cand = c.clone(); cand.inputs.remove(idx); if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } } }
    for idx in 0..c.inputs.len() { if c.inputs[idx].p0 == 0 { continue; } let mut cand = c.clone(); cand.inputs[idx].p0 = 0; if emit(cand, visitor).is_break() { return ControlFlow::Break(()); } }
    ControlFlow::Continue(())
}
fn mutate_bs4(c: &Bs4Case, g: &mut Source) -> Bs4Case {
    let mut m = c.clone();
    if !m.inputs.is_empty() && g.int(0u32..3) != 0 { let i = g.int(0usize..m.inputs.len()); m.inputs[i] = bs4_input(g); }
    else if m.inputs.len() < BS4_MAX_INPUTS { m.inputs.push(bs4_input(g)); }
    if !m.in_support() { m = c.clone(); }
    m
}
pub fn bs4_gen() -> impl ephyra::Gen<Value = Bs4Case> { gen_bs4.with_shrink(shrink_bs4).with_mutate(mutate_bs4).boxed() }
pub fn bs4_shrink_candidates(c: &Bs4Case) -> Vec<Bs4Case> { let mut v = Vec::new(); let _ = shrink_bs4(c, &mut |cand| { v.push(cand); ControlFlow::Continue(()) }); v }
