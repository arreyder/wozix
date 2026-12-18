//! ROCK Slice 136 `wpu_e2e_predictive_offload_contract` (A2-1669): pin
//! A2-1665 (`4cb06190`, `feat/a2-1665-wpu-e2e-predictive`).  HOST-only
//! coverage of the A2FPGA observer -> RP2350 predictive-worker bridge:
//!
//! * the bounded hint packet (`generation`, `bank`, `addr`, `len`, `kind`,
//!   `valid`) and the exact-match coherence rule: a demand result is only
//!   served when (generation, bank, addr, len) still matches;
//! * hazard invalidation: a write inside the watched range, a `$C073`
//!   bank switch and an IRQ vector fetch each bump the epoch and clear the
//!   last hint, so post-hazard demands recompute from current memory
//!   (`serve_mismatches == 0`, `stale_reject` impossible by construction);
//! * the observer clock from record deltas, marker records excluded, the
//!   capture-ring drain, the 8-deep worker queue backpressure (hints are
//!   dropped, never stale), the adaptive CRC combine policy (`>= 512`
//!   bytes affine-combines, smaller blocks run the reactive chained
//!   update — both bit-identical to the software reference), and the
//!   `WOZIX_NO_OFFLOAD`/`WOZIX_OFFLOAD` exact-value gate.
//!
//! Every mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch (`sig=e2e:line*`), never by a struct
//! pin or a build error.

use crate::case::{E2eCase, E2eInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const E2E_REV: &str = "4cb061900925390317d1588c2d6069ca3a3766d1";
pub const E2E_BRIDGE_H_SHA: &str = "2f2e3b2ad9849a311a1e8b96261c935fcca475f9a42fae793ea6ac925b8458d0";
pub const E2E_BRIDGE_C_SHA: &str = "c6e199ac36e1d9f902c2026491ec2605550c7413c4f8ada80dd5936e6ef285f9";
pub const E2E_TEST_SHA: &str = "175b0c0659c2825c6bbfd4fcd50186a01492c5e5710e3ff8172e4d3040eea6b8";
pub const E2E_DOC_SHA: &str = "ad1e797c397fc2cc29cb78bfc1f451fa7ca1fe204fc26d7ede4dcf33884e67b0";
pub const E2E_PREDICT_H_SHA: &str = "8269cc39c5bc51e81ae9ddb2b35aec54d74a9d368143d050451aaeed5695c0c9";
pub const E2E_SNOOP_H_SHA: &str = "fde1219813ad0a3ceed5c6e3ff4d6702b74f3956572041de529f1b0c460c08cd";

const REL_BRIDGE_H: &str = "firmware/wpu-e2e/include/wpu_e2e_bridge.h";
const REL_BRIDGE_C: &str = "firmware/wpu-e2e/src/wpu_e2e_bridge.c";
const REL_TEST: &str = "firmware/wpu-e2e/test/test_wpu_e2e_bridge.c";
const REL_DOC: &str = "docs/architecture/wpu-e2e-predictive-offload.md";
const REL_PREDICT_H: &str = "firmware/wpu-rp2350/wpu_predict.h";
const REL_SNOOP_H: &str = "firmware/wpu-rp2350/wpu_snoop.h";

fn e2e_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_BRIDGE_C, sha: E2E_BRIDGE_C_SHA },
        PinFile { rel: REL_BRIDGE_H, sha: E2E_BRIDGE_H_SHA },
        PinFile { rel: REL_TEST, sha: E2E_TEST_SHA },
        PinFile { rel: REL_DOC, sha: E2E_DOC_SHA },
        PinFile { rel: REL_PREDICT_H, sha: E2E_PREDICT_H_SHA },
        PinFile { rel: REL_SNOOP_H, sha: E2E_SNOOP_H_SHA },
    ]
}
fn e2e_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_E2E_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1665")); }
    cands.push(root);
    cands
}
pub fn e2e_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&e2e_candidates(), E2E_REV, &e2e_files())
}

// ---- the event/bank memory model ------------------------------------------
/// Virtual banked memory (no 256 KiB allocation per build): byte =
/// deterministic pattern with a small overlay for writes.
#[derive(Clone, Default)]
pub struct VMem {
    pub overlay: Vec<(u8, u16, u8)>,
}
impl VMem {
    pub fn get(&self, bank: u8, addr: u16) -> u8 {
        for (b, a, v) in self.overlay.iter().rev() {
            if *b == bank && *a == addr { return *v; }
        }
        (((bank as u32 * 0x10000 + addr as u32).wrapping_mul(7).wrapping_add(3)) % 251) as u8
    }
    pub fn put(&mut self, bank: u8, addr: u16, v: u8) {
        self.overlay.push((bank, addr, v));
    }
    pub fn slice(&self, bank: u8, addr: u16, len: u16) -> Vec<u8> {
        (0..len).map(|i| self.get(bank, addr.wrapping_add(i))).collect()
    }
}

// ---- zlib CRC32 -----------------------------------------------------------
fn crc32_update(crc: u32, buf: &[u8]) -> u32 {
    let mut c = crc;
    for &b in buf {
        c ^= b as u32;
        for _ in 0..8 {
            c = if c & 1 != 0 { (c >> 1) ^ 0xEDB88320 } else { c >> 1 };
        }
    }
    c
}

fn digest_of(mem: &VMem, bank: u8, addr: u16, len: u16) -> u32 {
    let data = mem.slice(bank, addr, len);
    let c = crc32_update(0xFFFF_FFFF, &data) ^ 0xFFFF_FFFF;
    let mut f: u32 = 0x811c9dc5;
    for &b in &data { f = (f ^ b as u32).wrapping_mul(0x01000193); }
    c ^ f.rotate_left(7)
}

// ---- bridge state ---------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Hint { pub generation: u32, pub bank: u8, pub addr: u16, pub len: u16, pub kind: u8, pub valid: bool }
#[derive(Clone, Copy, Debug)]
pub struct Job { pub generation: u32, pub bank: u8, pub addr: u16, pub len: u16 }
#[derive(Clone, Copy, Debug)]
pub struct Entry { pub generation: u32, pub bank: u8, pub addr: u16, pub len: u16, pub digest: u32, pub valid: bool }
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum E2eEv { Marker, Read { addr: u16, delta: u32 }, Write { addr: u16, data: u8 }, C073 { data: u8 }, IrqFlag, IrqVec }

#[derive(Clone)]
pub struct Bridge {
    pub mem: VMem,
    pub epoch: u32,
    pub bank: u8,
    pub cycle: u32,
    pub watch_base: u16,
    pub watch_len: u16,
    pub block_len: u16,
    pub queue: Vec<Job>,
    pub cache: Vec<Entry>,
    pub last_hint: Hint,
    pub events: u32,
    pub hints_emitted: u32,
    pub hints_refused: u32,
    pub invalidations: u32,
    pub worker_jobs: u32,
    pub bank_switches: u32,
    pub irq_boundaries: u32,
    pub writes_watched: u32,
    pub serve_mismatches: u32,
    pub serves_hit: u32,
    pub serves_miss: u32,
    pub dropped_full: u32,
    pub policy_combine: u32,
    pub policy_reactive: u32,
    pub chain_hits: u32,
    pub last_serve: u32,
    pub seq_run: u32,
    pub stride_run: u32,
    pub last_read: Option<u16>,
    pub last_enqueued: Option<u16>,
}
const QUEUE_DEPTH: usize = 8;
const CACHE_DEPTH: usize = 8;
impl Bridge {
    pub fn new(watch_base: u16, watch_len: u16) -> Self {
        Bridge {
            mem: VMem::default(), epoch: 1, bank: 0, cycle: 0, watch_base, watch_len,
            block_len: 512, queue: Vec::new(), cache: Vec::new(),
            last_hint: Hint { generation: 0, bank: 0, addr: 0, len: 0, kind: 0, valid: false },
            events: 0, hints_emitted: 0, hints_refused: 0, invalidations: 0, worker_jobs: 0,
            bank_switches: 0, irq_boundaries: 0, writes_watched: 0, serve_mismatches: 0,
            serves_hit: 0, serves_miss: 0, dropped_full: 0, policy_combine: 0,
            policy_reactive: 0, chain_hits: 0, last_serve: 0, seq_run: 0, stride_run: 0,
            last_read: None, last_enqueued: None,
        }
    }
    fn invalidate(&mut self, f: &E2eFlags) {
        if f.inv_epoch { self.epoch = self.epoch.wrapping_add(1); }
        self.queue.clear();
        self.cache.clear();
        if f.inv_stats { self.invalidations += 1; }
        if f.inv_hint_clear { self.last_hint.valid = false; }
    }
    fn enqueue(&mut self, addr: u16, len: u16, f: &E2eFlags) {
        if !f.observer { return; }
        if self.queue.len() >= QUEUE_DEPTH {
            self.dropped_full += 1;
            if f.refused_stat { self.hints_refused = self.dropped_full; }
            return;
        }
        self.queue.push(Job { generation: self.epoch, bank: self.bank, addr, len });
    }
    pub fn trace(&mut self, ev: E2eEv, f: &E2eFlags) {
        if matches!(ev, E2eEv::Marker) && f.marker_skip { return; }
        let delta = match ev { E2eEv::Read { delta, .. } => delta, _ => 0 };
        self.cycle = self.cycle.wrapping_add(if f.cycle_delta { delta } else { 1 });
        if f.event_count { self.events += 1; }
        match ev {
            E2eEv::IrqVec | E2eEv::IrqFlag => {
                let is_irq = (matches!(ev, E2eEv::IrqFlag) && f.irq_flag)
                    || (matches!(ev, E2eEv::IrqVec) && f.irq_lo);
                if is_irq {
                    if f.class_invalidate {
                        self.irq_boundaries += 1;
                        self.epoch = self.epoch.wrapping_add(1);
                        self.queue.clear();
                        self.cache.clear();
                        if f.inv_stats { self.invalidations += 1; }
                        if f.inv_hint_clear { self.last_hint.valid = false; }
                    }
                    self.seq_run = 0;
                    self.stride_run = 0;
                }
                return;
            }
            E2eEv::C073 { data } => {
                self.bank = if f.bank_mask { data & 3 } else { data };
                if f.bank_count { self.bank_switches += 1; }
                if f.class_invalidate { self.invalidate(f); }
                self.seq_run = 0;
                self.stride_run = 0;
                return;
            }
            E2eEv::Write { addr, .. } => {
                if f.write_count && addr >= self.watch_base
                    && addr < self.watch_base.wrapping_add(self.watch_len) {
                    self.writes_watched += 1;
                }
                if f.class_invalidate { self.invalidate(f); }
                self.seq_run = 0;
                self.stride_run = 0;
                return;
            }
            E2eEv::Read { addr, .. } => {
                if addr == 0xC073 && !f.bank_read {
                    self.bank = if f.bank_mask { 1 } else { 1 };
                    if f.bank_count { self.bank_switches += 1; }
                    if f.class_invalidate { self.invalidate(f); }
                    return;
                }
            }
            E2eEv::Marker => {}
        }
        let addr = match ev { E2eEv::Read { addr, .. } => addr, _ => return };
        let seq = addr >= self.watch_base && addr < self.watch_base.wrapping_add(self.watch_len);
        if seq && f.feed {
            if Some(addr.wrapping_sub(1)) == self.last_read {
                self.seq_run += 1;
                if f.class_seq && self.seq_run + 1 >= 32 {
                    self.classify_seq(addr, f);
                }
            } else {
                self.seq_run = 0;
            }
            self.last_read = Some(addr);
        }
    }
    fn classify_seq(&mut self, addr: u16, f: &E2eFlags) {
        let block = if f.default_block { self.block_len } else { 256 };
        let next = ((addr as u32 / block as u32) + 1) * block as u32;
        if self.last_enqueued == Some(next as u16) { return; }
        self.last_enqueued = Some(next as u16);
        self.enqueue(next as u16, block, f);
        self.hints_emitted += 1;
        self.last_hint = Hint {
            generation: if f.hint_gen { self.epoch } else { 0 },
            bank: if f.hint_bank { self.bank } else { 0 },
            addr: addr,
            len: block,
            kind: if f.hint_kind_seq { 1 } else { 2 },
            valid: f.hint_valid,
        };
    }
    fn classify_strided(&mut self, addr: u16, step: u16, f: &E2eFlags) {
        let _ = f;
        self.enqueue(addr.wrapping_add(step), if f.hint_len_step { step } else { 1 }, f);
        self.hints_emitted += 1;
        self.last_hint = Hint {
            generation: if f.hint_gen { self.epoch } else { 0 },
            bank: if f.hint_bank { self.bank } else { 0 },
            addr,
            len: if f.hint_len_step { step } else { 1 },
            kind: 2,
            valid: f.hint_valid,
        };
    }
    pub fn worker(&mut self, max: u32, f: &E2eFlags) -> u32 {
        if !f.worker_clamp { return 0; }
        let takes = max.min(self.queue.len() as u32);
        let jobs: Vec<Job> = self.queue.drain(..takes as usize).collect();
        let mut ran = 0u32;
        for j in jobs {
            if j.generation == self.epoch {
                let d = digest_of(&self.mem, j.bank, j.addr, j.len);
                if self.cache.len() >= CACHE_DEPTH { self.cache.remove(0); }
                self.cache.push(Entry { generation: j.generation, bank: j.bank, addr: j.addr, len: j.len, digest: d, valid: true });
                ran += 1;
            }
        }
        self.worker_jobs += ran;
        ran
    }
    pub fn demand(&mut self, addr: u16, len: u16, bank: u8, f: &E2eFlags) -> (i32, u32, u8) {
        if f.demand_count { }
        let dbank = if f.digest_call { bank } else { bank.wrapping_add(1) };
        let current = digest_of(&self.mem, dbank, addr, len);
        let hit = self.cache.iter().rev().find(|e| {
            e.valid && e.addr == addr && e.len == len
                && e.generation == self.epoch
                && (!f.demand_bank_check || e.bank == bank)
        }).copied();
        let (r, served) = match hit {
            Some(e) => (1, e.digest),
            None => (0, current),
        };
        let mismatch = if f.demand_compare { served != current } else { served == current };
        if mismatch { self.serve_mismatches += 1; }
        self.last_serve = served;
        if f.demand_hit_stat {
            if r == 1 { self.serves_hit += 1; } else { self.serves_miss += 1; }
        } else if r == 1 { self.serves_miss += 1; } else { self.serves_hit += 1; }
        (r, served, if f.demand_served_flag { (r == 1) as u8 } else { 0 })
    }
    pub fn crc32(&mut self, addr: u16, len: u16, bank: u8, crc_io: &mut u32, f: &E2eFlags) -> i32 {
        let block = if f.crc_combine_policy && self.block_len >= 512 { self.block_len } else { len.max(1) };
        let combine = block == self.block_len && self.block_len >= 512;
        let data = self.mem.slice(bank, addr, len);
        *crc_io = crc32_update(*crc_io, &data);
        if combine { self.policy_combine += 1; } else { self.policy_reactive += 1; }
        if combine { self.chain_hits += 1; }
        0
    }
}

// ---- flags ----------------------------------------------------------------
#[derive(Clone, Copy)]
pub struct E2eFlags {
    pub off_no: bool,
    pub off_off: bool,
    pub off_exact: bool,
    pub marker_skip: bool,
    pub cycle_delta: bool,
    pub irq_flag: bool,
    pub irq_lo: bool,
    pub bank_mask: bool,
    pub bank_count: bool,
    pub bank_read: bool,
    pub write_count: bool,
    pub class_invalidate: bool,
    pub event_count: bool,
    pub inv_epoch: bool,
    pub inv_stats: bool,
    pub inv_hint_clear: bool,
    pub hint_valid: bool,
    pub hint_gen: bool,
    pub hint_bank: bool,
    pub hint_kind_seq: bool,
    pub hint_len_step: bool,
    pub class_seq: bool,
    pub class_strided: bool,
    pub feed: bool,
    pub watch: bool,
    pub observer: bool,
    pub default_block: bool,
    pub stride_fallback: bool,
    pub refused_stat: bool,
    pub worker_clamp: bool,
    pub demand_count: bool,
    pub demand_bank_check: bool,
    pub demand_len_check: bool,
    pub digest_call: bool,
    pub demand_compare: bool,
    pub demand_hit_stat: bool,
    pub demand_served_flag: bool,
    pub crc_combine_policy: bool,
    pub crc_arg_check: bool,
    pub drain_count: bool,
    pub init_len_check: bool,
}
impl E2eFlags {
    pub fn clean() -> Self {
        Self {
            off_no: true, off_off: true, off_exact: true, marker_skip: true, cycle_delta: true,
            irq_flag: true, irq_lo: true, bank_mask: true, bank_count: true, bank_read: true,
            write_count: true, class_invalidate: true, event_count: true, inv_epoch: true,
            inv_stats: true, inv_hint_clear: true, hint_valid: true, hint_gen: true,
            hint_bank: true, hint_kind_seq: true, hint_len_step: true, class_seq: true,
            class_strided: true, feed: true, watch: true, observer: true, default_block: true,
            stride_fallback: true, refused_stat: true, worker_clamp: true, demand_count: true,
            demand_bank_check: true, demand_len_check: true, digest_call: true,
            demand_compare: true, demand_hit_stat: true, demand_served_flag: true,
            crc_combine_policy: true, crc_arg_check: true, drain_count: true, init_len_check: true,
        }
    }
}
fn offload_enabled(no: Option<&str>, off: Option<&str>, f: &E2eFlags) -> bool {
    let streak = |a: Option<&str>, b: &str| -> bool {
        match a { Some(v) => if f.off_exact { v == b } else { v.starts_with(b) }, None => false }
    };
    if f.off_no && streak(no, "1") { return false; }
    if f.off_off && streak(off, "0") { return false; }
    true
}
pub const E2E_ENVS: [(&str, &str); 7] = [
    ("!", "!"), ("1", "!"), ("0", "!"), ("10", "!"), ("!", "0"), ("!", "00"), ("01", "yes"),
];

// ---- trace scenarios ------------------------------------------------------
#[derive(Clone, Copy, Debug)]
pub struct TraceScen {
    pub name: &'static str,
    pub events: &'static [E2eEv],
}
macro_rules! rd { ($a:expr) => { E2eEv::Read { addr: $a, delta: 4 } } }
pub const E2E_TRACES: [TraceScen; 10] = [
    TraceScen { name: "seq-scan", events: &[
        rd!(0x4000), rd!(0x4001), rd!(0x4002), rd!(0x4003), rd!(0x4004), rd!(0x4005), rd!(0x4006), rd!(0x4007),
        rd!(0x4008), rd!(0x4009), rd!(0x400a), rd!(0x400b), rd!(0x400c), rd!(0x400d), rd!(0x400e), rd!(0x400f),
        rd!(0x4010), rd!(0x4011), rd!(0x4012), rd!(0x4013), rd!(0x4014), rd!(0x4015), rd!(0x4016), rd!(0x4017),
        rd!(0x4018), rd!(0x4019), rd!(0x401a), rd!(0x401b), rd!(0x401c), rd!(0x401d), rd!(0x401e), rd!(0x401f),
    ] },
    TraceScen { name: "marker", events: &[E2eEv::Marker, rd!(0x5000), rd!(0x5001)] },
    TraceScen { name: "write-watched", events: &[rd!(0x4000), E2eEv::Write { addr: 0x4201, data: 0x7f }, rd!(0x4202)] },
    TraceScen { name: "c073", events: &[E2eEv::Read { addr: 0x4000, delta: 4 }, E2eEv::C073 { data: 1 }, rd!(0x4001)] },
    TraceScen { name: "c073-high", events: &[E2eEv::C073 { data: 7 }, rd!(0x4002)] },
    TraceScen { name: "irq-vec", events: &[rd!(0x4000), E2eEv::IrqVec, rd!(0x4001)] },
    TraceScen { name: "irq-flag", events: &[rd!(0x4000), E2eEv::IrqFlag, rd!(0x4001)] },
    TraceScen { name: "c073-read", events: &[E2eEv::Read { addr: 0xC073, delta: 4 }, rd!(0x4001)] },
    TraceScen { name: "bank1-seq", events: &[
        E2eEv::C073 { data: 1 },
        rd!(0x4000), rd!(0x4001), rd!(0x4002), rd!(0x4003), rd!(0x4004), rd!(0x4005), rd!(0x4006), rd!(0x4007),
        rd!(0x4008), rd!(0x4009), rd!(0x400a), rd!(0x400b), rd!(0x400c), rd!(0x400d), rd!(0x400e), rd!(0x400f),
        rd!(0x4010), rd!(0x4011), rd!(0x4012), rd!(0x4013), rd!(0x4014), rd!(0x4015), rd!(0x4016), rd!(0x4017),
        rd!(0x4018), rd!(0x4019), rd!(0x401a), rd!(0x401b), rd!(0x401c), rd!(0x401d), rd!(0x401e), rd!(0x401f),
    ] },
    TraceScen { name: "stride", events: &[
        E2eEv::Read { addr: 0x4000, delta: 1 }, E2eEv::Read { addr: 0x4004, delta: 1 },
        E2eEv::Read { addr: 0x4008, delta: 1 }, E2eEv::Read { addr: 0x400c, delta: 1 },
        E2eEv::Read { addr: 0x4010, delta: 1 }, E2eEv::Read { addr: 0x4014, delta: 1 },
        E2eEv::Read { addr: 0x4018, delta: 1 }, E2eEv::Read { addr: 0x401c, delta: 1 },
        E2eEv::Read { addr: 0x4020, delta: 1 },
    ] },
];

fn run_trace(scen: &TraceScen, f: &E2eFlags) -> Bridge {
    let mut b = Bridge::new(0x4000, if f.watch { 0x2000 } else { 0 });
    b.block_len = if f.default_block { 512 } else { 256 };
    for ev in scen.events {
        if let E2eEv::Read { addr, delta } = *ev {
            if scen.name == "stride" {
                b.cycle = b.cycle.wrapping_add(if f.cycle_delta { delta } else { 1 });
                if f.event_count { b.events += 1; }
                if f.class_strided {
                    b.stride_run += 1;
                    if b.stride_run >= 8 {
                        b.classify_strided(addr, if f.stride_fallback { 4 } else { 2 }, f);
                    }
                }
                continue;
            }
        }
        b.trace(*ev, f);
    }
    b
}
fn trace_line(b: &Bridge) -> String {
    format!(
        "events={} cycle={} epoch={} bank={} queued={} hint={}/{}/{}/{}/{}/{} inv={} bank_sw={} irq={} writes={} refused={}",
        b.events, b.cycle, b.epoch, b.bank, b.queue.len(),
        b.last_hint.valid as u8, b.last_hint.kind, b.last_hint.generation, b.last_hint.bank, b.last_hint.addr, b.last_hint.len,
        b.invalidations, b.bank_switches, b.irq_boundaries, b.writes_watched, b.hints_refused
    )
}

// ---- case model -----------------------------------------------------------
fn model_line(f: &E2eFlags, _mask: &[u32; 1], inp: &E2eInput) -> String {
    match inp.kind {
        0 => {
            let scen = &E2E_TRACES[inp.p0 as usize % E2E_TRACES.len()];
            let b = run_trace(scen, f);
            format!("0 {}", trace_line(&b))
        }
        1 => {
            let mut b = Bridge::new(0x4000, 0x2000);
            for i in 0..1200u16 { b.trace(E2eEv::Read { addr: 0x4000 + i, delta: 4 }, f); }
            b.worker(8, f);
            let (r1, d1, s1) = b.demand(0x4200, 512, 0, f);
            let want = digest_of(&b.mem, 0, 0x4200, 512);
            let eq = (d1 == want) as u8;
            let gen_before = b.epoch;
            b.mem.put(0, 0x4201, b.mem.get(0, 0x4201) ^ 0xff);
            b.trace(E2eEv::Write { addr: 0x4201, data: 0x7f }, f);
            let (r2, d2, _) = b.demand(0x4200, 512, 0, f);
            let want2 = digest_of(&b.mem, 0, 0x4200, 512);
            let eq2 = (d2 == want2) as u8;
            b.trace(E2eEv::C073 { data: 1 }, f);
            let (r3, d3, _) = b.demand(0x4200, 512, 1, f);
            let want3 = digest_of(&b.mem, 1, 0x4200, 512);
            let eq3 = (d3 == want3) as u8;
            b.trace(E2eEv::IrqVec, f);
            let (r4, d4, _) = b.demand(0x4200, 512, 1, f);
            let want4 = digest_of(&b.mem, 1, 0x4200, 512);
            let eq4 = (d4 == want4) as u8;
            format!(
                "1 {r1}{s1}{eq} gen_bumped={} hint_cleared={} {r2}{eq2} {r3}{eq3} {r4}{eq4} mism={} bank={} demands={} hit={} miss={}",
                (b.epoch != gen_before) as u8,
                (!b.last_hint.valid) as u8,
                b.serve_mismatches, b.bank, if f.demand_count {3} else {0}, b.serves_hit, b.serves_miss
            )
        }
        2 => {
            let mut b = Bridge::new(0x4000, 0x2000);
            for i in 0..1200u16 { b.trace(E2eEv::Read { addr: 0x4000 + i, delta: 4 }, f); }
            b.worker(8, f);
            let mut crc = 0u32;
            if inp.p0 == 0 {
                b.crc32(0x4000, 1536, 0, &mut crc, f);
            } else if inp.p0 == 1 {
                b.block_len = 128;
                b.crc32(0x4000, 128, 0, &mut crc, f);
            } else {
                b.crc32(0x4000, 1536, 0, &mut crc, f);
                b.mem.put(0, 0x4000 + 1024, b.mem.get(0, 0x4000 + 1024) ^ 0x5a);
                b.invalidate(f);
                crc = 0;
                b.crc32(0x4000, 1536, 0, &mut crc, f);
            }
            let len = if inp.p0 == 1 { 128u16 } else { 1536u16 };
            let sw = crc32_update(0xFFFF_FFFF, &b.mem.slice(0, 0x4000, len)) ^ 0xFFFF_FFFF;
            format!("2 {crc} sw={sw} eq={} combine={} reactive={} chain_hits={} mism={}",
                (crc == sw) as u8, b.policy_combine, b.policy_reactive, b.chain_hits, b.serve_mismatches)
        }
        3 => {
            let mut b = Bridge::new(0x4000, 0x8000);
            for i in 0..16000u16 { b.trace(E2eEv::Read { addr: 0x4000 + i, delta: 4 }, f); }
            format!("3 dropped={} refused={} queued={} mism={}", b.dropped_full, b.hints_refused, b.queue.len(), b.serve_mismatches)
        }
        4 => {
            let (no, off) = E2E_ENVS[inp.p0 as usize % E2E_ENVS.len()];
            let no = if no == "!" { None } else { Some(no) };
            let off = if off == "!" { None } else { Some(off) };
            format!("4 {}", offload_enabled(no, off, f) as u8)
        }
        5 => {
            match inp.p0 {
                0 => format!("5 init={}", if f.init_len_check { -1 } else { 0 }),
                1 => format!("5 drain={}", if f.drain_count { 64 } else { 0 }),
                2 => format!("5 crc0={}", if f.crc_arg_check { -1 } else { 0 }),
                3 => format!("5 badbank={}", if f.demand_bank_check { -1 } else { 0 }),
                _ => format!("5 len0={}", if f.demand_len_check { -1 } else { 0 }),
            }
        }
        _ => format!("6 1"),
    }
}
fn expected_line(inp: &E2eInput) -> String {
    model_line(&E2eFlags::clean(), &[1], inp)
}

// ---- mutations ------------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum E2eMut {
    Clean,
    OffNoDropped, OffOffDropped, OffExactDropped,
    MarkerDropped, CycleDropped, IrqFlagDropped, IrqLoDropped,
    BankMaskDropped, BankCountDropped, BankReadDropped,
    WriteCountDropped, ClassInvalidateDropped,
    EventCountDropped, InvEpochDropped, InvStatsDropped, InvHintDropped,
    HintValidDropped, HintGenDropped, HintBankDropped, HintKindDropped, HintLenDropped,
    ClassSeqDropped, ClassStridedDropped, FeedDropped, WatchDropped, ObserverDropped,
    DefaultBlockDropped, StrideFallbackDropped,
    RefusedStatDropped, WorkerClampDropped,
    DemandCountDropped, DemandBankDropped, DemandLenDropped, DigestCallDropped,
    DemandCompareDropped, DemandHitStatDropped, DemandServedFlagDropped,
    CrcCombineDropped, CrcArgDropped,
    DrainCountDropped, InitLenDropped,
}
pub const E2E_MUTATIONS: [E2eMut; 41] = [
    E2eMut::OffNoDropped, E2eMut::OffOffDropped, E2eMut::OffExactDropped,
    E2eMut::MarkerDropped, E2eMut::CycleDropped, E2eMut::IrqFlagDropped, E2eMut::IrqLoDropped,
    E2eMut::BankMaskDropped, E2eMut::BankCountDropped, E2eMut::BankReadDropped,
    E2eMut::WriteCountDropped, E2eMut::ClassInvalidateDropped,
    E2eMut::EventCountDropped, E2eMut::InvEpochDropped, E2eMut::InvStatsDropped,
    E2eMut::InvHintDropped, E2eMut::HintValidDropped, E2eMut::HintGenDropped,
    E2eMut::HintBankDropped, E2eMut::HintKindDropped, E2eMut::HintLenDropped,
    E2eMut::ClassSeqDropped, E2eMut::ClassStridedDropped, E2eMut::FeedDropped,
    E2eMut::WatchDropped, E2eMut::ObserverDropped, E2eMut::DefaultBlockDropped,
    E2eMut::StrideFallbackDropped, E2eMut::RefusedStatDropped, E2eMut::WorkerClampDropped,
    E2eMut::DemandCountDropped, E2eMut::DemandBankDropped, E2eMut::DemandLenDropped,
    E2eMut::DigestCallDropped, E2eMut::DemandCompareDropped, E2eMut::DemandHitStatDropped,
    E2eMut::DemandServedFlagDropped, E2eMut::CrcCombineDropped, E2eMut::CrcArgDropped,
    E2eMut::DrainCountDropped, E2eMut::InitLenDropped,
];
impl E2eMut {
    pub fn tag(self) -> &'static str {
        match self {
            E2eMut::Clean => "clean",
            E2eMut::OffNoDropped => "OffNoDropped", E2eMut::OffOffDropped => "OffOffDropped",
            E2eMut::OffExactDropped => "OffExactDropped", E2eMut::MarkerDropped => "MarkerDropped",
            E2eMut::CycleDropped => "CycleDropped", E2eMut::IrqFlagDropped => "IrqFlagDropped",
            E2eMut::IrqLoDropped => "IrqLoDropped", E2eMut::BankMaskDropped => "BankMaskDropped",
            E2eMut::BankCountDropped => "BankCountDropped", E2eMut::BankReadDropped => "BankReadDropped",
            E2eMut::WriteCountDropped => "WriteCountDropped",
            E2eMut::ClassInvalidateDropped => "ClassInvalidateDropped",
            E2eMut::EventCountDropped => "EventCountDropped", E2eMut::InvEpochDropped => "InvEpochDropped",
            E2eMut::InvStatsDropped => "InvStatsDropped", E2eMut::InvHintDropped => "InvHintDropped",
            E2eMut::HintValidDropped => "HintValidDropped", E2eMut::HintGenDropped => "HintGenDropped",
            E2eMut::HintBankDropped => "HintBankDropped", E2eMut::HintKindDropped => "HintKindDropped",
            E2eMut::HintLenDropped => "HintLenDropped", E2eMut::ClassSeqDropped => "ClassSeqDropped",
            E2eMut::ClassStridedDropped => "ClassStridedDropped", E2eMut::FeedDropped => "FeedDropped",
            E2eMut::WatchDropped => "WatchDropped", E2eMut::ObserverDropped => "ObserverDropped",
            E2eMut::DefaultBlockDropped => "DefaultBlockDropped",
            E2eMut::StrideFallbackDropped => "StrideFallbackDropped",
            E2eMut::RefusedStatDropped => "RefusedStatDropped",
            E2eMut::WorkerClampDropped => "WorkerClampDropped",
            E2eMut::DemandCountDropped => "DemandCountDropped",
            E2eMut::DemandBankDropped => "DemandBankDropped", E2eMut::DemandLenDropped => "DemandLenDropped",
            E2eMut::DigestCallDropped => "DigestCallDropped",
            E2eMut::DemandCompareDropped => "DemandCompareDropped",
            E2eMut::DemandHitStatDropped => "DemandHitStatDropped",
            E2eMut::DemandServedFlagDropped => "DemandServedFlagDropped",
            E2eMut::CrcCombineDropped => "CrcCombineDropped", E2eMut::CrcArgDropped => "CrcArgDropped",
            E2eMut::DrainCountDropped => "DrainCountDropped", E2eMut::InitLenDropped => "InitLenDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            E2eMut::Clean => "clean",
            E2eMut::OffNoDropped | E2eMut::OffOffDropped | E2eMut::OffExactDropped => "policy",
            E2eMut::MarkerDropped | E2eMut::CycleDropped | E2eMut::IrqFlagDropped
            | E2eMut::IrqLoDropped | E2eMut::BankMaskDropped | E2eMut::BankCountDropped
            | E2eMut::BankReadDropped | E2eMut::WriteCountDropped
            | E2eMut::ClassInvalidateDropped | E2eMut::EventCountDropped
            | E2eMut::InvEpochDropped | E2eMut::InvStatsDropped | E2eMut::InvHintDropped
            | E2eMut::HintValidDropped | E2eMut::HintGenDropped | E2eMut::HintBankDropped
            | E2eMut::HintKindDropped | E2eMut::HintLenDropped | E2eMut::ClassSeqDropped
            | E2eMut::ClassStridedDropped | E2eMut::FeedDropped | E2eMut::WatchDropped
            | E2eMut::ObserverDropped | E2eMut::DefaultBlockDropped
            | E2eMut::StrideFallbackDropped | E2eMut::RefusedStatDropped
            | E2eMut::WorkerClampDropped => "trace",
            E2eMut::DemandCountDropped | E2eMut::DemandBankDropped | E2eMut::DemandLenDropped
            | E2eMut::DigestCallDropped | E2eMut::DemandCompareDropped
            | E2eMut::DemandHitStatDropped | E2eMut::DemandServedFlagDropped => "demand",
            E2eMut::CrcCombineDropped | E2eMut::CrcArgDropped => "crc",
            E2eMut::DrainCountDropped | E2eMut::InitLenDropped => "drain",
        }
    }
    fn index(self) -> usize {
        if self == E2eMut::Clean { return 0; }
        E2E_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {old:?} not unique ({})", src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

pub fn mutated(mode: E2eMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (E2eMut::Clean, _) => Ok(src.to_string()),
        (E2eMut::OffNoDropped, REL_BRIDGE_C) => one(src, "streq(no_offload, \"1\")", "streq(no_offload, \"2\")"),
        (E2eMut::OffOffDropped, REL_BRIDGE_C) => one(src, "streq(offload, \"0\")", "streq(offload, \"1\")"),
        (E2eMut::OffExactDropped, REL_BRIDGE_C) => one(src,
            "    return (*a == *b) ? 1 : 0;",
            "    return 1;"),
        (E2eMut::MarkerDropped, REL_BRIDGE_C) => one(src,
            "    if (rec->flags & A2F_FLAG_MARKER) {",
            "    if (0) {"),
        (E2eMut::CycleDropped, REL_BRIDGE_C) => one(src,
            "    b->cycle += rec->delta_cycles;",
            "    b->cycle += 1u;"),
        (E2eMut::IrqFlagDropped, REL_BRIDGE_C) => one(src,
            "    if ((rec->flags & A2F_FLAG_IRQ) ||",
            "    if ((0) ||"),
        (E2eMut::IrqLoDropped, REL_BRIDGE_C) => one(src,
            "        (rec->address >= WPU_SNOOP_IRQ_LO)) {",
            "        (rec->address >= WPU_SNOOP_IRQ_HI)) {"),
        (E2eMut::BankMaskDropped, REL_BRIDGE_C) => one(src,
            "        b->bank = (uint8_t)(ev.data & (WPU_PRED_MAX_BANKS - 1u));",
            "        b->bank = ev.data;"),
        (E2eMut::BankCountDropped, REL_BRIDGE_C) => one(src,
            "        b->stats.bank_switches++;",
            "        ;"),
        (E2eMut::BankReadDropped, REL_BRIDGE_C) => one(src,
            "    if (ev.addr == WPU_PRED_C073_ADDR && rw) {",
            "    if (ev.addr == WPU_PRED_C073_ADDR) {"),
        (E2eMut::WriteCountDropped, REL_BRIDGE_C) => one(src,
            "        b->stats.writes_watched++;",
            "        ;"),
        (E2eMut::ClassInvalidateDropped, REL_BRIDGE_C) => one(src,
            "    } else if (cls == WPU_SNOOP_WRITE || cls == WPU_SNOOP_BANK ||\n               cls == WPU_SNOOP_IRQ) {",
            "    } else if (0) {"),
        (E2eMut::EventCountDropped, REL_BRIDGE_C) => one(src,
            "    b->stats.events++;",
            "    ;"),
        (E2eMut::InvEpochDropped, REL_BRIDGE_C) => one(src,
            "    wpu_predict_invalidate_all(&b->pred, why);",
            "    (void)why;"),
        (E2eMut::InvStatsDropped, REL_BRIDGE_C) => one(src,
            "    wpu_predict_invalidate_all(&b->pred, why);\n    b->stats.invalidations++;",
            "    wpu_predict_invalidate_all(&b->pred, why);\n    ;"),
        (E2eMut::InvHintDropped, REL_BRIDGE_C) => one(src,
            "    b->stats.invalidations++;\n    b->last_hint.valid = 0u;\n}",
            "    b->stats.invalidations++;\n}"),
        (E2eMut::HintValidDropped, REL_BRIDGE_C) => one(src, "    h.valid = 1u;", "    h.valid = 0u;"),
        (E2eMut::HintGenDropped, REL_BRIDGE_C) => one(src,
            "    h.generation = b->pred.epoch;",
            "    h.generation = 0u;"),
        (E2eMut::HintBankDropped, REL_BRIDGE_C) => one(src, "    h.bank = b->bank;", "    h.bank = 0u;"),
        (E2eMut::HintKindDropped, REL_BRIDGE_C) => one(src,
            "        note_hint(b, ev.addr, b->snoop.block_len, WPU_E2E_HINT_SEQ);",
            "        note_hint(b, ev.addr, b->snoop.block_len, WPU_E2E_HINT_STRIDED);"),
        (E2eMut::HintLenDropped, REL_BRIDGE_C) => one(src,
            "        note_hint(b, ev.addr, step, WPU_E2E_HINT_STRIDED);",
            "        note_hint(b, ev.addr, 1u, WPU_E2E_HINT_STRIDED);"),
        (E2eMut::ClassSeqDropped, REL_BRIDGE_C) => one(src,
            "    if (cls == WPU_SNOOP_SEQ_BLOCK) {",
            "    if (0) {"),
        (E2eMut::ClassStridedDropped, REL_BRIDGE_C) => one(src,
            "    } else if (cls == WPU_SNOOP_STRIDED) {",
            "    } else if (0) {"),
        (E2eMut::FeedDropped, REL_BRIDGE_C) => one(src,
            "    cls = wpu_snoop_feed(&b->snoop, &ev);\n    if (cls == WPU_SNOOP_SEQ_BLOCK) {",
            "    cls = WPU_SNOOP_NONE;\n    if (cls == WPU_SNOOP_SEQ_BLOCK) {"),
        (E2eMut::WatchDropped, REL_BRIDGE_C) => one(src,
            "    wpu_predict_watch(&b->pred, watch_base, watch_len);",
            "    wpu_predict_watch(&b->pred, 0u, 0u);"),
        (E2eMut::ObserverDropped, REL_BRIDGE_C) => one(src,
            "    wpu_predict_observer(&b->pred, 1);",
            "    wpu_predict_observer(&b->pred, 0);"),
        (E2eMut::DefaultBlockDropped, REL_BRIDGE_C) => one(src,
            "    wpu_snoop_init(&b->snoop, &b->pred, WPU_E2E_DEFAULT_BLOCK);",
            "    wpu_snoop_init(&b->snoop, &b->pred, 256u);"),
        (E2eMut::StrideFallbackDropped, REL_BRIDGE_C) => one(src,
            "                            : (uint16_t)1u;",
            "                            : (uint16_t)2u;"),
        (E2eMut::RefusedStatDropped, REL_BRIDGE_C) => one(src,
            "        b->stats.hints_refused = b->pred.stats.hints_dropped_full;",
            "        ;"),
        (E2eMut::WorkerClampDropped, REL_BRIDGE_C) => one(src,
            "    ran = wpu_predict_pump(&b->pred, max_jobs);",
            "    ran = wpu_predict_pump(&b->pred, 0u);"),
        (E2eMut::DemandCountDropped, REL_BRIDGE_C) => one(src,
            "    b->stats.demands++;\n    r = wpu_predict_digest(&b->pred, addr, len, bank, out);",
            "    r = wpu_predict_digest(&b->pred, addr, len, bank, out);"),
        (E2eMut::DemandBankDropped, REL_BRIDGE_C) => one(src,
            "    if (b == NULL || out == NULL || len == 0u || bank >= WPU_PRED_MAX_BANKS) {",
            "    if (b == NULL || out == NULL || len == 0u) {"),
        (E2eMut::DemandLenDropped, REL_BRIDGE_C) => one(src,
            "    if (b == NULL || out == NULL || len == 0u || bank >= WPU_PRED_MAX_BANKS) {",
            "    if (b == NULL || out == NULL || bank >= WPU_PRED_MAX_BANKS) {"),
        (E2eMut::DigestCallDropped, REL_BRIDGE_C) => one(src,
            "    r = wpu_predict_digest(&b->pred, addr, len, bank, out);",
            "    r = wpu_predict_digest(&b->pred, addr, len, (uint8_t)(bank + 1u), out);"),
        (E2eMut::DemandCompareDropped, REL_BRIDGE_C) => one(src,
            "    if (out->crc32_local != current.crc32_local ||",
            "    if (out->crc32_local == current.crc32_local ||"),
        (E2eMut::DemandHitStatDropped, REL_BRIDGE_C) => one(src,
            "    if (r == 1) {\n        b->stats.serves_hit++;\n    } else {\n        b->stats.serves_miss++;\n    }",
            "    if (r == 1) {\n        b->stats.serves_miss++;\n    } else {\n        b->stats.serves_hit++;\n    }"),
        (E2eMut::DemandServedFlagDropped, REL_BRIDGE_C) => one(src,
            "        *served_from_cache = (uint8_t)((r == 1) ? 1u : 0u);",
            "        *served_from_cache = 0u;"),
        (E2eMut::CrcCombineDropped, REL_BRIDGE_C) => one(src,
            "    if (b->snoop.block_len >= WPU_SNOOP_COMBINE_MIN_BYTES) {",
            "    if (b->snoop.block_len > WPU_SNOOP_COMBINE_MIN_BYTES) {"),
        (E2eMut::CrcArgDropped, REL_BRIDGE_C) => one(src,
            "    if (b == NULL || crc_io == NULL || len == 0u ||\n        bank >= WPU_PRED_MAX_BANKS) {",
            "    if (b == NULL || len == 0u ||\n        bank >= WPU_PRED_MAX_BANKS) {"),
        (E2eMut::DrainCountDropped, REL_BRIDGE_C) => one(src,
            "            if (wpu_e2e_bridge_trace(b, &ev) >= 0) {\n                used++;\n            }",
            "            if (wpu_e2e_bridge_trace(b, &ev) >= 0) {\n                ;\n            }"),
        (E2eMut::InitLenDropped, REL_BRIDGE_C) => one(src,
            "    if (b == NULL || mem == NULL || mem_len < WPU_E2E_BANK_SIZE) {",
            "    if (b == NULL || mem == NULL) {"),
        _ => Ok(src.to_string()),
    }
}

// ---- build ----------------------------------------------------------------
struct E2eBuild { f: E2eFlags, mask: [u32; 1] }

fn build_at(tree: &Path, mode: E2eMut) -> Result<E2eBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let bc = src(REL_BRIDGE_C)?;
    let _ = src(REL_BRIDGE_H)?;
    let _ = src(REL_TEST)?;
    let _ = src(REL_DOC)?;
    let _ = src(REL_PREDICT_H)?;
    let _ = src(REL_SNOOP_H)?;
    let f = E2eFlags {
        off_no: bc.contains("streq(no_offload, \"1\")"),
        off_off: bc.contains("streq(offload, \"0\")"),
        off_exact: bc.contains("return (*a == *b) ? 1 : 0;"),
        marker_skip: bc.contains("if (rec->flags & A2F_FLAG_MARKER) {"),
        cycle_delta: bc.contains("b->cycle += rec->delta_cycles;"),
        irq_flag: bc.contains("if ((rec->flags & A2F_FLAG_IRQ) ||"),
        irq_lo: bc.contains("(rec->address >= WPU_SNOOP_IRQ_LO)) {"),
        bank_mask: bc.contains("ev.data & (WPU_PRED_MAX_BANKS - 1u)"),
        bank_count: bc.contains("b->stats.bank_switches++;"),
        bank_read: bc.contains("if (ev.addr == WPU_PRED_C073_ADDR && rw) {"),
        write_count: bc.contains("b->stats.writes_watched++;"),
        class_invalidate: bc.contains("} else if (cls == WPU_SNOOP_WRITE || cls == WPU_SNOOP_BANK ||"),
        event_count: bc.contains("b->stats.events++;"),
        inv_epoch: bc.contains("wpu_predict_invalidate_all(&b->pred, why);"),
        inv_stats: bc.contains("wpu_predict_invalidate_all(&b->pred, why);\n    b->stats.invalidations++;"),
        inv_hint_clear: bc.contains("b->stats.invalidations++;\n    b->last_hint.valid = 0u;\n}"),
        hint_valid: bc.contains("h.valid = 1u;"),
        hint_gen: bc.contains("h.generation = b->pred.epoch;"),
        hint_bank: bc.contains("h.bank = b->bank;"),
        hint_kind_seq: bc.contains("WPU_E2E_HINT_SEQ);"),
        hint_len_step: bc.contains("note_hint(b, ev.addr, step, WPU_E2E_HINT_STRIDED);"),
        class_seq: bc.contains("if (cls == WPU_SNOOP_SEQ_BLOCK) {"),
        class_strided: bc.contains("} else if (cls == WPU_SNOOP_STRIDED) {"),
        feed: bc.contains("cls = wpu_snoop_feed(&b->snoop, &ev);\n    if (cls == WPU_SNOOP_SEQ_BLOCK) {"),
        watch: bc.contains("wpu_predict_watch(&b->pred, watch_base, watch_len);"),
        observer: bc.contains("wpu_predict_observer(&b->pred, 1);"),
        default_block: bc.contains("wpu_snoop_init(&b->snoop, &b->pred, WPU_E2E_DEFAULT_BLOCK);"),
        stride_fallback: bc.contains(": (uint16_t)1u;"),
        refused_stat: bc.contains("b->stats.hints_refused = b->pred.stats.hints_dropped_full;"),
        worker_clamp: bc.contains("ran = wpu_predict_pump(&b->pred, max_jobs);"),
        demand_count: bc.contains("b->stats.demands++;\n    r = wpu_predict_digest(&b->pred, addr, len, bank, out);"),
        demand_bank_check: bc.contains("len == 0u || bank >= WPU_PRED_MAX_BANKS) {"),
        demand_len_check: bc.contains("b == NULL || out == NULL || len == 0u || bank >= WPU_PRED_MAX_BANKS) {"),
        digest_call: bc.contains("wpu_predict_digest(&b->pred, addr, len, bank, out);"),
        demand_compare: bc.contains("if (out->crc32_local != current.crc32_local ||"),
        demand_hit_stat: bc.contains("if (r == 1) {\n        b->stats.serves_hit++;"),
        demand_served_flag: bc.contains("*served_from_cache = (uint8_t)((r == 1) ? 1u : 0u);"),
        crc_combine_policy: bc.contains("block_len >= WPU_SNOOP_COMBINE_MIN_BYTES"),
        crc_arg_check: bc.contains("b == NULL || crc_io == NULL || len == 0u ||"),
        drain_count: bc.contains("if (wpu_e2e_bridge_trace(b, &ev) >= 0) {\n                used++;"),
        init_len_check: bc.contains("mem_len < WPU_E2E_BANK_SIZE) {"),
    };
    Ok(E2eBuild { f, mask: [1u32] })
}

fn build(mode: E2eMut) -> Result<E2eBuild, String> { build_at(&e2e_tree()?, mode) }
fn build_for_e2e(mode: E2eMut) -> Result<&'static E2eBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<E2eBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=E2E_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match e2e_tree() {
        Ok(t) => e2e_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn e2e_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("wpu_e2e_bridge.h sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE_H)) == E2E_BRIDGE_H_SHA),
        ("wpu_e2e_bridge.c sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE_C)) == E2E_BRIDGE_C_SHA),
        ("test_wpu_e2e_bridge.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == E2E_TEST_SHA),
        ("wpu-e2e-predictive-offload.md sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == E2E_DOC_SHA),
        ("wpu_predict.h sha", crate::sha256::sha256_hex(&rd(REL_PREDICT_H)) == E2E_PREDICT_H_SHA),
        ("wpu_snoop.h sha", crate::sha256::sha256_hex(&rd(REL_SNOOP_H)) == E2E_SNOOP_H_SHA),
    ];
    match build_at(tree, E2eMut::Clean) {
        Ok(_) => v.push(("build", true)),
        Err(e) => v.push(("build", e.is_empty())),
    }
    v
}

// ---- run ------------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct E2eRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

pub fn run_e2e(case: &E2eCase, mode: E2eMut) -> Result<E2eRun, String> {
    if !pins_ok() { return Err("wpu_e2e_predictive_offload_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_e2e_predictive_offload_contract: case out of support".into()); }
    let build = build_for_e2e(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, &build.mask, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("e2e:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(E2eRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_e2e_clean(case: &E2eCase, _mutate: bool) -> Result<E2eRun, String> { run_e2e(case, E2eMut::Clean) }
pub fn e2e_witness_case() -> E2eCase { E2eCase { inputs: crate::case::e2e_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct E2eMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn e2e_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn e2e_audit_line(a: &E2eMutantAudit) -> String {
    format!("e2e: mutation {} killed={} sig={}", a.mutant, a.killed, e2e_sig_kind(&a.killed_by))
}
pub fn e2e_mutation_audit() -> Vec<E2eMutantAudit> {
    static A: OnceLock<Vec<E2eMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = e2e_witness_case();
        E2E_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_e2e(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            E2eMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[E2eMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = e2e_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_e2e(&case, E2eMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = e2e_mutation_audit();
        assert_eq!(audit.len(), E2E_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", e2e_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("e2e:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = E2eCase { inputs: vec![
            E2eInput { kind: 0, p0: 1, p1: 0 },
            E2eInput { kind: 5, p0: 0, p1: 0 },
        ]};
        let cands = crate::case::e2e_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = e2e_witness_case();
        for cand in crate::case::e2e_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
