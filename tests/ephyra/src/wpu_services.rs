//! ROCK Slice 135 `wpu_mmio_and_svc_offload_contract` (A2-1655): pin
//! A2-1653 (`8f415888`, includes A2-1650 `c4749e1c`).  Deterministic,
//! HOST/model-only coverage of the WPU zero-framing MMIO window and the
//! shared streaming services:
//!
//! * the `$C0n0..$C0nF` register model (`wpu_mmio.c`): little-endian
//!   operand/result lanes, CTRL `START|OP` execution, CTRL readback =
//!   last op, read-only ID/STATUS, FEED streaming into all three engines,
//!   ops 1..6 (MUL, DIVMOD with divisor-0 `q=0xFFFFFFFF, r=a, ERR`,
//!   CRC16, CRC32, CRC-FINAL, CRC32-POSIX), the remainder reuse of B and
//!   the finalized/complemented results;
//! * the SDK dispatch (`wpu_offload.c`/`wpu.h`): the `SYS_KSTAT`
//!   capability gate (`MAUX_CAP_WPU` bit or WPU slot), the env override,
//!   the ID probe, wide-operand math and `len >= 16`/fresh-stream CRC
//!   rules, with the software references bit-identical to the MMIO path;
//! * the streaming services (`wpu_svc.c`/`cksum.c`): POSIX cksum takeover
//!   from the first >=16-byte chunk, the low-first octet-count fold and
//!   complemented finish, the SHA-256 oneshot CoGS gate, and PackBits RLE
//!   encode/decode.
//!
//! Every mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch (`sig=wsv:line*`), never by a struct
//! pin or a build error.

use crate::case::{WsvCase, WsvInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WSP_REV: &str = "8f415888a6e54144e98a7c54a040714b1c661999";
pub const WSP_MMIO_H_SHA: &str = "983ad292137e98db237d519dec481d82c49011663822b1bdb25610b3ce39b11c";
pub const WSP_MMIO_C_SHA: &str = "3edb73ef3709e183adad3b8eab6673264a33f1ec6eb612ba81bd523dd9a2543f";
pub const WSP_WPU_H_SHA: &str = "6a4577968343478608b8de20d7186f9b3bb05b4ebed4213d2dad57a7609dc33b";
pub const WSP_WPU_SVC_H_SHA: &str = "a46901e0bee222393eacb8cee3ef397b9fc90f551aebcd31c66a60535ac4e169";
pub const WSP_OFFLOAD_C_SHA: &str = "26ccf7b5c0944fc11f1965c9260d15614999b22e96e1da82e9553a0da3f2addc";
pub const WSP_SVC_C_SHA: &str = "51a1ce647cbe7246c47152157c13a5e723fd0b480b9449849a0d16c77c971372";
pub const WSP_CKSUM_SHA: &str = "589708fd8b14ac4db0a75965d636f548a2b83edbd4393293e3e33e7da218dc65";
pub const WSP_PATCH_SHA: &str = "cb1f9d8b3e08bdeb64be6734c102d4e23213c5f0eaa581356e91522fd1e07c07";

const REL_MMIO_H: &str = "firmware/wpu-rp2350/wpu_mmio.h";
const REL_MMIO_C: &str = "firmware/wpu-rp2350/wpu_mmio.c";
const REL_WPU_H: &str = "sdk/maux/include/wpu.h";
const REL_WPU_SVC_H: &str = "sdk/maux/include/wpu_svc.h";
const REL_OFFLOAD_C: &str = "sdk/maux/common/wpu_offload.c";
const REL_SVC_C: &str = "sdk/maux/common/wpu_svc.c";
const REL_CKSUM: &str = "apps/maux/cksum.c";
const REL_PATCH: &str = "ports/sbase/patches/0009-sha256sum-wpu-offload-env-gate.patch";

fn wsv_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MMIO_C, sha: WSP_MMIO_C_SHA },
        PinFile { rel: REL_MMIO_H, sha: WSP_MMIO_H_SHA },
        PinFile { rel: REL_WPU_H, sha: WSP_WPU_H_SHA },
        PinFile { rel: REL_WPU_SVC_H, sha: WSP_WPU_SVC_H_SHA },
        PinFile { rel: REL_OFFLOAD_C, sha: WSP_OFFLOAD_C_SHA },
        PinFile { rel: REL_SVC_C, sha: WSP_SVC_C_SHA },
        PinFile { rel: REL_CKSUM, sha: WSP_CKSUM_SHA },
        PinFile { rel: REL_PATCH, sha: WSP_PATCH_SHA },
    ]
}
fn wsv_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WSP_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1653")); }
    cands.push(root);
    cands
}
pub fn wsv_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wsv_candidates(), WSP_REV, &wsv_files())
}

// ---- the MMIO register model ---------------------------------------------
#[derive(Clone, Copy)]
pub struct WsvFlags {
    // firmware/wpu-rp2350/wpu_mmio.c
    pub mmio_id: bool,
    pub mmio_ready: bool,
    pub mmio_crc16_init: bool,
    pub mmio_crc32_init: bool,
    pub mmio_crc16_init_op: bool,
    pub mmio_crc32_init_op: bool,
    pub mmio_feed16: bool,
    pub mmio_feed32: bool,
    pub mmio_feed_posix: bool,
    pub mmio_ctrl_op_bits: bool,
    pub mmio_mul: bool,
    pub mmio_rem: bool,
    pub mmio_div0_err: bool,
    pub mmio_div0_q: bool,
    pub mmio_engine_sel: bool,
    pub mmio_final_posix: bool,
    pub mmio_final32: bool,
    pub mmio_put32: bool,
    // sdk/maux/common/wpu_offload.c
    pub off_crc16_poly: bool,
    pub off_crc32_poly: bool,
    pub off_crc32_reflect: bool,
    pub off_posix_poly: bool,
    pub off_posix_msb: bool,
    pub off_math_wide: bool,
    pub off_crc_min_len: bool,
    pub off_crc_fresh: bool,
    pub off_avail_cap: bool,
    pub off_avail_slot: bool,
    pub off_avail_base: bool,
    pub off_avail_id: bool,
    // sdk/maux/common/wpu_svc.c
    pub svc_min_chunk: bool,
    pub svc_len_lo: bool,
    pub svc_on_device: bool,
    pub svc_feed: bool,
    pub svc_finish_bytes: bool,
    pub svc_sw_final: bool,
    pub svc_exec_start: bool,
    pub svc_cogs_worthwhile: bool,
    pub svc_cogs_len: bool,
    pub svc_cogs_enable: bool,
    pub svc_cogs_open: bool,
    pub svc_sha_fallback: bool,
    // PackBits RLE
    pub rle_enc_run: bool,
    pub rle_enc_flush_len: bool,
    pub rle_enc_finish: bool,
    pub rle_enc_edge: bool,
    pub rle_dec_repeat: bool,
    pub rle_dec_nop: bool,
    // apps/maux/cksum.c + the sha256sum patch gate
    pub cksum_named: bool,
    pub cksum_open_rc: bool,
    pub patch_gate: bool,
}
impl WsvFlags {
    pub fn clean() -> Self {
        Self {
            mmio_id: true, mmio_ready: true, mmio_crc16_init: true, mmio_crc32_init: true,
            mmio_crc16_init_op: true, mmio_crc32_init_op: true,
            mmio_feed16: true, mmio_feed32: true, mmio_feed_posix: true,
            mmio_ctrl_op_bits: true, mmio_mul: true, mmio_rem: true, mmio_div0_err: true,
            mmio_div0_q: true, mmio_engine_sel: true, mmio_final_posix: true, mmio_final32: true,
            mmio_put32: true,
            off_crc16_poly: true, off_crc32_poly: true, off_crc32_reflect: true,
            off_posix_poly: true, off_posix_msb: true, off_math_wide: true,
            off_crc_min_len: true, off_crc_fresh: true, off_avail_cap: true,
            off_avail_slot: true, off_avail_base: true, off_avail_id: true,
            svc_min_chunk: true, svc_len_lo: true, svc_on_device: true, svc_feed: true,
            svc_finish_bytes: true, svc_sw_final: true, svc_exec_start: true,
            svc_cogs_worthwhile: true, svc_cogs_len: true, svc_cogs_enable: true,
            svc_cogs_open: true, svc_sha_fallback: true,
            rle_enc_run: true, rle_enc_flush_len: true, rle_enc_finish: true,
            rle_enc_edge: true, rle_dec_repeat: true, rle_dec_nop: true,
            cksum_named: true, cksum_open_rc: true, patch_gate: true,
        }
    }
}

/// The capability facts a case supplies (kstat record, env override, base).
#[derive(Clone, Copy, Debug)]
pub struct WsvEnv {
    pub offload_env: bool,
    pub kstat_ok: bool,
    pub cap_bit: bool,
    pub slot: i32,
    pub base: bool,
}

pub const WSV_ENVS: [WsvEnv; 6] = [
    WsvEnv { offload_env: true, kstat_ok: true, cap_bit: true, slot: -1, base: true },
    WsvEnv { offload_env: true, kstat_ok: true, cap_bit: false, slot: 4, base: true },
    WsvEnv { offload_env: false, kstat_ok: true, cap_bit: true, slot: -1, base: true },
    WsvEnv { offload_env: true, kstat_ok: false, cap_bit: true, slot: -1, base: true },
    WsvEnv { offload_env: true, kstat_ok: true, cap_bit: false, slot: -1, base: true },
    WsvEnv { offload_env: true, kstat_ok: true, cap_bit: true, slot: -1, base: false },
];

#[derive(Clone)]
pub struct Wm {
    pub regs: [u8; 16],
    pub crc16: u16,
    pub crc32: u32,
    pub crcposix: u32,
    pub last_op: u8,
    pub engine: u8,
}
pub const ID_VALUE: u8 = 0x57;
const ST_READY: u8 = 0x80;
const ST_ERR: u8 = 0x01;
const CTL_START: u8 = 0x80;

fn sw_crc16(crc: u16, buf: &[u8], f: &WsvFlags) -> u16 {
    let mut c = crc;
    for &b in buf {
        c ^= (b as u16) << 8;
        for _ in 0..8 {
            c = if c & 0x8000 != 0 {
                (c << 1) ^ if f.off_crc16_poly { 0x1021 } else { 0x1020 }
            } else {
                c << 1
            };
        }
    }
    c
}
fn sw_crc32(crc: u32, buf: &[u8], f: &WsvFlags) -> u32 {
    let mut c = crc;
    let poly = if f.off_crc32_poly { 0xEDB88320u32 } else { 0xEDB88321u32 };
    for &b in buf {
        c ^= b as u32;
        for _ in 0..8 {
            let bit = if f.off_crc32_reflect { c & 1 } else { c & 2 };
            c = if bit != 0 { (c >> 1) ^ poly } else { c >> 1 };
        }
    }
    c
}
fn sw_crcposix(crc: u32, buf: &[u8], f: &WsvFlags) -> u32 {
    let mut c = crc;
    let poly = if f.off_posix_poly { 0x04C11DB7u32 } else { 0x04C11DB6u32 };
    for &b in buf {
        c ^= if f.off_posix_msb { (b as u32) << 24 } else { (b as u32) << 16 };
        for _ in 0..8 {
            c = if c & 0x8000_0000 != 0 { (c << 1) ^ poly } else { c << 1 };
        }
    }
    c
}
fn sw_divmod(a: u32, b: u32, f: &WsvFlags) -> (u32, u32) {
    if b == 0 {
        return if f.mmio_div0_q { (0xFFFF_FFFF, a) } else { (0, a) };
    }
    (a / b, a % b)
}

impl Wm {
    pub fn reset(f: &WsvFlags) -> Wm {
        let mut m = Wm {
            regs: [0; 16],
            crc16: if f.mmio_crc16_init { 0xFFFF } else { 0 },
            crc32: if f.mmio_crc32_init { 0xFFFF_FFFF } else { 0 },
            crcposix: 0,
            last_op: 0,
            engine: 32,
        };
        m.regs[0] = if f.mmio_id { ID_VALUE } else { 0 };
        m.regs[1] = if f.mmio_ready { ST_READY } else { 0 };
        m
    }
    fn get32(&self, reg: usize) -> u32 {
        (self.regs[reg] as u32) | ((self.regs[reg + 1] as u32) << 8)
            | ((self.regs[reg + 2] as u32) << 16) | ((self.regs[reg + 3] as u32) << 24)
    }
    fn put32(&mut self, reg: usize, v: u32, f: &WsvFlags) {
        if f.mmio_put32 {
            self.regs[reg] = v as u8;
            self.regs[reg + 1] = (v >> 8) as u8;
            self.regs[reg + 2] = (v >> 16) as u8;
            self.regs[reg + 3] = (v >> 24) as u8;
        } else {
            self.regs[reg] = (v >> 24) as u8;
            self.regs[reg + 1] = (v >> 16) as u8;
            self.regs[reg + 2] = (v >> 8) as u8;
            self.regs[reg + 3] = v as u8;
        }
    }
    fn feed(&mut self, b: u8, f: &WsvFlags) {
        if f.mmio_feed16 { self.crc16 = sw_crc16(self.crc16, &[b], f); }
        if f.mmio_feed32 { self.crc32 = sw_crc32(self.crc32, &[b], f); }
        if f.mmio_feed_posix { self.crcposix = sw_crcposix(self.crcposix, &[b], f); }
    }
    fn exec(&mut self, op: u8, f: &WsvFlags) {
        let a = self.get32(4);
        let b = self.get32(8);
        self.last_op = op;
        self.regs[1] &= !ST_ERR;
        match op {
            1 => {
                let v = if f.mmio_mul { a.wrapping_mul(b) } else { a.wrapping_add(b) };
                self.put32(12, v, f);
            }
            2 => {
                let (q, rem) = sw_divmod(a, b, f);
                if b == 0 && f.mmio_div0_err { self.regs[1] |= ST_ERR; }
                self.put32(12, q, f);
                self.put32(8, if f.mmio_rem { rem } else { q }, f);
            }
            3 => { self.crc16 = if f.mmio_crc16_init_op { 0xFFFF } else { 0 }; self.engine = 16; }
            4 => { self.crc32 = if f.mmio_crc32_init_op { 0xFFFF_FFFF } else { 0 }; self.engine = 32; }
            6 => { self.crcposix = 0; self.engine = 33; }
            5 => {
                let v = if !f.mmio_engine_sel {
                    self.crc32 ^ 0xFFFF_FFFF
                } else if self.engine == 16 {
                    self.crc16 as u32
                } else if self.engine == 33 {
                    if f.mmio_final_posix { !self.crcposix } else { self.crcposix }
                } else if f.mmio_final32 {
                    self.crc32 ^ 0xFFFF_FFFF
                } else {
                    self.crc32
                };
                self.put32(12, v, f);
            }
            _ => {}
        }
        self.regs[1] |= ST_READY;
    }
    pub fn write(&mut self, reg: usize, val: u8, f: &WsvFlags) {
        if reg >= 16 { return; }
        if reg == 2 {
            self.regs[reg] = val & 0x0F;
            if val & CTL_START != 0 {
                let op = if f.mmio_ctrl_op_bits { val & 0x07 } else { (val >> 3) & 0x07 };
                self.exec(op, f);
            }
            return;
        }
        if reg == 3 { self.feed(val, f); return; }
        if reg == 0 || reg == 1 { return; }
        self.regs[reg] = val;
    }
    pub fn read(&self, reg: usize) -> u8 {
        if reg >= 16 { return 0; }
        if reg == 2 { return self.last_op; }
        if reg == 3 { return 0; }
        self.regs[reg]
    }
    fn rd32(&self, reg: usize) -> u32 { self.get32(reg) }
    fn wr32(&mut self, reg: usize, v: u32, f: &WsvFlags) { self.put32(reg, v, f); }
}

/// `maux_wpu_available()` + the call-site ID probe.
fn wpu_available(env: WsvEnv, m: &Wm, f: &WsvFlags) -> bool {
    if !env.offload_env { return false; }
    if !env.kstat_ok { return false; }
    if f.off_avail_base && !env.base { return false; }
    let cap = f.off_avail_cap && env.cap_bit;
    let slot = f.off_avail_slot && env.slot >= 0;
    if !(cap || slot) { return false; }
    m.read(0) == if f.off_avail_id { ID_VALUE } else { 0x58 }
}
fn math_wide(a: u32, b: u32, f: &WsvFlags) -> bool {
    if f.off_math_wide { a > 0xFFFF || b > 0xFFFF } else { a > 0xFFFF && b > 0xFFFF }
}

/// (value, path) for the SDK math dispatch (path 1 = MMIO).
fn disp_mul(a: u32, b: u32, env: WsvEnv, f: &WsvFlags) -> (u32, u8) {
    let mut m = Wm::reset(f);
    if wpu_available(env, &m, f) && math_wide(a, b, f) {
        m.wr32(4, a, f); m.wr32(8, b, f);
        m.write(2, CTL_START | 1, f);
        return (m.rd32(12), 1);
    }
    (a.wrapping_mul(b), 0)
}
fn disp_div(a: u32, b: u32, env: WsvEnv, f: &WsvFlags) -> (u32, u32, u8) {
    let mut m = Wm::reset(f);
    if wpu_available(env, &m, f) && math_wide(a, b, f) {
        m.wr32(4, a, f); m.wr32(8, b, f);
        m.write(2, CTL_START | 2, f);
        return (m.rd32(12), m.rd32(8), 1);
    }
    let (q, r) = sw_divmod(a, b, f);
    (q, r, 0)
}
fn disp_crc16(crc: u16, buf: &[u8], env: WsvEnv, f: &WsvFlags) -> (u16, u8) {
    let mut m = Wm::reset(f);
    let min = if f.off_crc_min_len { 16 } else { 15 };
    let fresh = if f.off_crc_fresh { crc == 0xFFFF } else { true };
    if wpu_available(env, &m, f) && buf.len() >= min && fresh {
        m.write(2, CTL_START | 3, f);
        for &b in buf { m.write(3, b, f); }
        m.write(2, CTL_START | 5, f);
        return (m.rd32(12) as u16, 1);
    }
    (sw_crc16(crc, buf, f), 0)
}
fn disp_crc32(crc: u32, buf: &[u8], env: WsvEnv, f: &WsvFlags) -> (u32, u8) {
    let mut m = Wm::reset(f);
    let min = if f.off_crc_min_len { 16 } else { 15 };
    let fresh = if f.off_crc_fresh { crc == 0xFFFF_FFFF } else { true };
    if wpu_available(env, &m, f) && buf.len() >= min && fresh {
        m.write(2, CTL_START | 4, f);
        for &b in buf { m.write(3, b, f); }
        m.write(2, CTL_START | 5, f);
        return (m.rd32(12) ^ 0xFFFF_FFFF, 1);
    }
    (sw_crc32(crc, buf, f), 0)
}

// ---- the streaming cksum service -----------------------------------------
#[derive(Clone, Copy)]
pub struct Ck {
    pub crc: u32,
    pub len_lo: u32,
    pub len_hi: u32,
    pub on_device: bool,
    pub started: bool,
}
fn ck_init() -> Ck { Ck { crc: 0, len_lo: 0, len_hi: 0, on_device: false, started: false } }

fn ck_update(ctx: &mut Ck, m: &mut Wm, env: WsvEnv, buf: &[u8], f: &WsvFlags) {
    let len = buf.len() as u32;
    ctx.len_lo = if f.svc_len_lo { ctx.len_lo.wrapping_add(len) } else { ctx.len_lo.wrapping_add(1) };
    if ctx.len_lo < len { ctx.len_hi += 1; }
    if ctx.on_device {
        for &b in buf {
            if f.svc_feed { m.write(3, b, f); }
        }
        return;
    }
    let min = if f.svc_min_chunk { 16 } else { 8 };
    if !ctx.started && buf.len() >= min && wpu_available(env, m, f) {
        // svc_exec(POSIX_INIT): CTRL without START when mutated
        m.write(2, if f.svc_exec_start { CTL_START | 6 } else { 6 }, f);
        if f.svc_on_device {
            ctx.on_device = true;
            ctx.started = true;
            for &b in buf { m.write(3, b, f); }
            return;
        }
    }
    ctx.started = true;
    ctx.crc = sw_crcposix(ctx.crc, buf, f);
}
fn ck_finish(ctx: &mut Ck, m: &mut Wm, _env: WsvEnv, f: &WsvFlags) -> u32 {
    let mut lo = ctx.len_lo;
    let mut hi = ctx.len_hi;
    if ctx.on_device {
        while lo != 0 {
            let b = if f.svc_finish_bytes { lo as u8 } else { (lo >> 8) as u8 };
            m.write(3, b, f);
            lo >>= 8;
        }
        while hi != 0 {
            m.write(3, hi as u8, f);
            hi >>= 8;
        }
        m.write(2, if f.svc_exec_start { CTL_START | 5 } else { 5 }, f);
        return m.rd32(12);
    }
    while lo != 0 {
        ctx.crc = sw_crcposix(ctx.crc, &[lo as u8], f);
        lo >>= 8;
    }
    while hi != 0 {
        ctx.crc = sw_crcposix(ctx.crc, &[hi as u8], f);
        hi >>= 8;
    }
    if f.svc_sw_final { !ctx.crc } else { ctx.crc }
}
/// The full streaming run over chunked input: (selected value, octet count,
/// the software-path value for the equivalence check, path used).
fn cksum_run(buf: &[u8], chunks: &[usize], env: WsvEnv, f: &WsvFlags) -> (u32, u32, u32, u8) {
    let mut m = Wm::reset(f);
    let mut ctx = ck_init();
    let mut off = 0usize;
    for &c in chunks {
        let end = (off + c).min(buf.len());
        ck_update(&mut ctx, &mut m, env, &buf[off..end], f);
        off = end;
    }
    let path = ctx.on_device as u8;
    let value = ck_finish(&mut ctx, &mut m, env, f);
    // The software reference over the same stream.
    let sw = {
        let mut crc = 0u32;
        crc = sw_crcposix(crc, buf, f);
        let mut lo = buf.len() as u32;
        while lo != 0 { crc = sw_crcposix(crc, &[lo as u8], f); lo >>= 8; }
        !crc
    };
    (value, ctx.len_lo, sw, path)
}

// ---- the SHA-256 oneshot gate --------------------------------------------
fn digest32(buf: &[u8], f: &WsvFlags) -> [u8; 32] {
    if !f.svc_sha_fallback { return [0u8; 32]; }
    let mut out = [0u8; 32];
    let mut h: u64 = 0xcbf29ce484222325;
    for (i, &b) in buf.iter().enumerate() {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
        out[i % 32] ^= (h >> ((i % 8) * 8)) as u8;
    }
    out
}
/// (engine: "sw"/"cogs", digest).
fn sha_oneshot(buf: &[u8], declared: u32, env: WsvEnv, f: &WsvFlags) -> (&'static str, [u8; 32]) {
    let len = declared as usize;
    let len_ok = if f.svc_cogs_len { len <= 0xFFFF } else { len < 0xFFFF };
    let worthwhile = f.svc_cogs_worthwhile;
    let enabled = if f.svc_cogs_enable { env.offload_env && env.kstat_ok } else { true };
    let open_ok = f.svc_cogs_open;
    if len_ok && worthwhile && enabled && open_ok {
        return ("cogs", digest32(buf, f));
    }
    ("sw", digest32(buf, f))
}

// ---- PackBits RLE ---------------------------------------------------------
fn rle_encode(buf: &[u8], f: &WsvFlags) -> Vec<u8> {
    fn flush_lit(out: &mut Vec<u8>, lit: &mut Vec<u8>, n: usize, f: &WsvFlags) {
        out.push(if f.rle_enc_flush_len { (n - 1) as u8 } else { n as u8 });
        out.extend_from_slice(&lit[..n]);
        lit.drain(..n);
    }
    let mut out = Vec::new();
    let mut lit: Vec<u8> = Vec::new();
    let mut i = 0usize;
    while i < buf.len() {
        let b = buf[i];
        lit.push(b);
        let cap_edge = if f.rle_enc_edge { 128 } else { 127 };
        if lit.len() == cap_edge {
            if lit.len() >= 3 && lit[lit.len() - 2] == b && lit[lit.len() - 3] == b {
                let run = 3 + buf[i.saturating_sub(2)..].iter().filter(|&&x| x == b).count().saturating_sub(3);
                let mut run = run.min(128);
                if run >= 3 {
                    { let ll = lit.len(); if ll > run { flush_lit(&mut out, &mut lit, ll - run, f); } }
                    out.push(if f.rle_enc_run { (257 - run) as u8 } else { (256 - run) as u8 });
                    out.push(b);
                    lit.clear();
                    i += 1;
                    continue;
                }
                let _ = run;
            }
            flush_lit(&mut out, &mut lit, cap_edge, f);
            i += 1;
            continue;
        }
        if lit.len() >= 3 && b == lit[lit.len() - 2] && b == lit[lit.len() - 3] {
            let mut run = 3usize;
            i += 1;
            while i < buf.len() && buf[i] == b && run < 128 {
                run += 1;
                i += 1;
            }
            { let ll = lit.len(); if ll > run { flush_lit(&mut out, &mut lit, ll - run, f); } }
            out.push(if f.rle_enc_run { (257 - run) as u8 } else { (256 - run) as u8 });
            out.push(b);
            lit.clear();
            continue;
        }
        i += 1;
    }
    if f.rle_enc_finish && !lit.is_empty() {
        let ll = lit.len();
        flush_lit(&mut out, &mut lit, ll, f);
    }
    out
}
fn rle_decode(enc: &[u8], f: &WsvFlags) -> Vec<u8> {
    let mut out = Vec::new();
    let mut valid = false;
    let mut left: i32 = 0;
    let mut i = 0usize;
    while i < enc.len() {
        if !valid {
            let h = enc[i]; i += 1;
            let nop = if f.rle_dec_nop { h == 0x80 } else { h == 0x81 };
            if nop { continue; }
            valid = true;
            left = if h < 0x80 { h as i32 + 1 } else { -(257 - h as i32) };
            continue;
        }
        if left > 0 {
            out.push(enc[i]); i += 1;
            left -= 1;
            if left == 0 { valid = false; }
        } else {
            let b = enc[i]; i += 1;
            let n = if f.rle_dec_repeat { -left } else { left };
            for _ in 0..n { out.push(b); }
            valid = false;
        }
    }
    out
}

// ---- case model -----------------------------------------------------------
pub const WSV_PATTERNS: [&[u8]; 6] = [
    b"",
    b"abcabcabc",
    b"aaaaaaaaaaaaaaa",
    b"0123456789abcdef",
    b"The quick brown fox jumps over the lazy dog 0123456789",
    b"ABABABABABCDCDCDCDCDCDCDCDCDCDCDCDCDCDCDCDCD",
];
fn pattern_bytes(idx: usize) -> Vec<u8> {
    let p = WSV_PATTERNS[idx];
    if p.is_empty() {
        // a deterministic 300-byte pattern for RLE and CRC breadth
        (0..300u32).map(|i| (((i * 7 + 3) % 13) as u8 + b'A')).collect()
    } else {
        p.to_vec()
    }
}
pub const WSV_CHUNKS: [&[usize]; 5] = [
    &[1],
    &[16],
    &[8, 16, 32],
    &[4_096],
    &[16, 16, 16],
];
fn model_line(f: &WsvFlags, mask: &[u32; 3], inp: &WsvInput) -> String {
    match inp.kind {
        0 => {
            // One MMIO op with fixed operands; report R0/B0/STATUS/CTRL.
            let (op, a, b) = WSV_OPS[inp.p0 as usize];
            let mut m = Wm::reset(f);
            if op == 0xFF {
                // reset state only: ID, R0, B0, STATUS, CTRL
                return format!("0 {} {} {} {} {}", m.read(0), m.rd32(12), m.rd32(8), m.read(1), m.read(2));
            }
            m.wr32(4, a, f); m.wr32(8, b, f);
            m.write(2, CTL_START | op, f);
            format!("0 {} {} {} {}", m.rd32(12), m.rd32(8), m.read(1), m.read(2))
        }
        1 => {
            let engine = inp.p1 as usize;
            let chunking = inp.p2 as usize;
            let mut m = Wm::reset(f);
            let init = match engine { 0 => CTL_START | 3, 1 => CTL_START | 4, _ => CTL_START | 6 };
            m.write(2, init, f);
            let _ = chunking;
            let buf = WSV_STREAMS[inp.p0 as usize];
            for &b in buf { m.write(3, b, f); }
            m.write(2, CTL_START | 5, f);
            format!("1 {}", m.rd32(12))
        }
        2 => {
            let (a, b, len) = WSV_DISPATCH[inp.p1 as usize];
            let env = WSV_ENVS[inp.p2 as usize];
            let buf: Vec<u8> = (0..len).map(|i| (i as u8).wrapping_mul(7).wrapping_add(3)).collect();
            let out = match inp.p0 {
                0 => { let (v, p) = disp_mul(a, b, env, f); format!("2 {v} {p}") }
                1 => { let (q, r, p) = disp_div(a, b, env, f); format!("2 {q} {r} {p}") }
                2 => {
                    let (v, p) = disp_crc16(0xFFFF, &buf, env, f);
                    let sw = sw_crc16(0xFFFF, &buf, f);
                    format!("2 {v} {p} {}", (v == sw) as u8)
                }
                3 => {
                    let (v, p) = disp_crc32(0xFFFF_FFFF, &buf, env, f);
                    let sw = sw_crc32(0xFFFF_FFFF, &buf, f);
                    format!("2 {v} {p} {}", (v == sw) as u8)
                }
                4 => {
                    let (v, p) = disp_crc16(0x1234, &buf, env, f);
                    let sw = sw_crc16(0x1234, &buf, f);
                    format!("2 {v} {p} {}", (v == sw) as u8)
                }
                _ => {
                    let (v, p) = disp_crc32(0x1234_5678, &buf, env, f);
                    let sw = sw_crc32(0x1234_5678, &buf, f);
                    format!("2 {v} {p} {}", (v == sw) as u8)
                }
            };
            out
        }
        3 => {
            let buf = pattern_bytes(inp.p0 as usize);
            let env = WSV_ENVS[inp.p2 as usize];
            let (v, len_lo, sw, path) = cksum_run(&buf, WSV_CHUNKS[inp.p1 as usize], env, f);
            format!("3 {v} {len_lo} {path} {}", (v == sw) as u8)
        }
        4 => {
            let buf = pattern_bytes(inp.p0 as usize);
            let env = WSV_ENVS[inp.p2 as usize];
            let declared = match inp.p1 { 1 => 0xFFFFu32, 2 => 0x1_0000u32, _ => buf.len() as u32 };
            let (engine, d) = sha_oneshot(&buf, declared, env, f);
            let hex: String = d.iter().take(8).map(|b| format!("{b:02x}")).collect();
            format!("4 {engine} {hex}")
        }
        5 => {
            if inp.p1 == 1 {
                // decode a hand-built PackBits stream (proves the NOP and
                // repeat headers, which the encoder never emits)
                let enc = WSV_RLE_STREAMS[(inp.p0 as usize) % WSV_RLE_STREAMS.len()];
                let dec = rle_decode(enc, f);
                let hash: u64 = dec.iter().fold(0xcbf29ce484222325u64, |h, &b| {
                    (h ^ b as u64).wrapping_mul(0x100000001b3)
                });
                return format!("5 {hash:016x} {}", dec.len());
            }
            let buf = pattern_bytes(inp.p0 as usize);
            let enc = rle_encode(&buf, f);
            let dec = rle_decode(&enc, f);
            let hash: u64 = enc.iter().fold(0xcbf29ce484222325u64, |h, &b| {
                (h ^ b as u64).wrapping_mul(0x100000001b3)
            });
            format!("5 {hash:016x} {} {}", dec.len(), (dec == buf) as u8)
        }
        _ => format!("6 {}", mask[inp.p0 as usize]),
    }
}
/// `(op, a, b)` for the MMIO direct queries: mul widths, div edges, CRC ops.
pub const WSV_OPS: [(u8, u32, u32); 13] = [
    (1, 3, 4),
    (1, 0x1234_5678, 0x9abc_def0),
    (1, 0xFFFF_FFFF, 0xFFFF_FFFF),
    (2, 100, 7),
    (2, 0x8000_0000, 3),
    (2, 5, 0),
    (2, 0, 9),
    (3, 0, 0),
    (4, 0, 0),
    (6, 0, 0),
    (5, 0, 0),
    (7, 0, 0),
    (0xFF, 0, 0),
];
pub const WSV_STREAMS: [&[u8]; 4] = [
    b"",
    b"abc",
    b"0123456789abcdef",
    b"the quick brown fox jumps over the lazy dog",
];
pub const WSV_DISPATCH: [(u32, u32, u32); 7] = [
    (3, 4, 3),
    (0x1_0000, 1, 16),
    (5, 0, 16),
    (0xFFFF_FFFF, 7, 3),
    (0, 0, 0),
    (0x1_0000, 0x1_0000, 32),
    (1, 2, 15),
];
/// Hand-built PackBits streams: NOP, a repeat header and literals.
pub const WSV_RLE_STREAMS: [&[u8]; 3] = [
    &[0x80, 0x02, b'A', b'B', b'C'],
    &[0x80, 0xFD, b'Z'],
    &[0x02, b'X', b'Y', b'Z'],
];
fn full_masks() -> [u32; 3] { [0x3, 0x1, 0x1] }
fn expected_line(inp: &WsvInput) -> String {
    model_line(&WsvFlags::clean(), &full_masks(), inp)
}

// ---- mutations ------------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WsvMut {
    Clean,
    MmioIdDropped, MmioReadyDropped, MmioCrc16InitDropped, MmioCrc32InitDropped,
    MmioFeed16Dropped, MmioFeed32Dropped, MmioFeedPosixDropped, MmioCtrlBitsDropped,
    MmioMulDropped, MmioRemDropped, MmioDiv0ErrDropped, MmioDiv0QDropped,
    MmioEngineSelDropped, MmioFinalPosixDropped, MmioFinal32Dropped, MmioPut32Dropped,
    OffCrc16PolyDropped, OffCrc32PolyDropped, OffCrc32ReflectDropped, OffPosixPolyDropped,
    OffPosixMsbDropped, OffMathWideDropped, OffCrcMinLenDropped, OffCrcFreshDropped,
    OffAvailCapDropped, OffAvailSlotDropped, OffAvailBaseDropped, OffAvailIdDropped,
    SvcMinChunkDropped, SvcLenLoDropped, SvcOnDeviceDropped, SvcFeedDropped,
    SvcFinishBytesDropped, SvcSwFinalDropped, SvcExecStartDropped,
    SvcCogsWorthwhileDropped, SvcCogsLenDropped, SvcCogsEnableDropped, SvcCogsOpenDropped,
    SvcShaFallbackDropped,
    RleEncRunDropped, RleEncFlushLenDropped, RleEncFinishDropped, RleEncEdgeDropped,
    RleDecRepeatDropped, RleDecNopDropped,
    CksumNamedDropped, CksumOpenRcDropped, PatchGateDropped,
}
pub const WSV_MUTATIONS: [WsvMut; 49] = [
    WsvMut::MmioIdDropped, WsvMut::MmioReadyDropped, WsvMut::MmioCrc16InitDropped,
    WsvMut::MmioCrc32InitDropped, WsvMut::MmioFeed16Dropped, WsvMut::MmioFeed32Dropped,
    WsvMut::MmioFeedPosixDropped, WsvMut::MmioCtrlBitsDropped, WsvMut::MmioMulDropped,
    WsvMut::MmioRemDropped, WsvMut::MmioDiv0ErrDropped, WsvMut::MmioDiv0QDropped,
    WsvMut::MmioEngineSelDropped, WsvMut::MmioFinalPosixDropped, WsvMut::MmioFinal32Dropped,
    WsvMut::MmioPut32Dropped,
    WsvMut::OffCrc16PolyDropped, WsvMut::OffCrc32PolyDropped, WsvMut::OffCrc32ReflectDropped,
    WsvMut::OffPosixPolyDropped, WsvMut::OffPosixMsbDropped, WsvMut::OffMathWideDropped,
    WsvMut::OffCrcMinLenDropped, WsvMut::OffCrcFreshDropped,
    WsvMut::OffAvailCapDropped, WsvMut::OffAvailSlotDropped, WsvMut::OffAvailBaseDropped,
    WsvMut::OffAvailIdDropped,
    WsvMut::SvcMinChunkDropped, WsvMut::SvcLenLoDropped, WsvMut::SvcOnDeviceDropped,
    WsvMut::SvcFeedDropped, WsvMut::SvcFinishBytesDropped, WsvMut::SvcSwFinalDropped,
    WsvMut::SvcExecStartDropped,
    WsvMut::SvcCogsWorthwhileDropped, WsvMut::SvcCogsLenDropped, WsvMut::SvcCogsEnableDropped,
    WsvMut::SvcCogsOpenDropped, WsvMut::SvcShaFallbackDropped,
    WsvMut::RleEncRunDropped, WsvMut::RleEncFlushLenDropped, WsvMut::RleEncFinishDropped,
    WsvMut::RleEncEdgeDropped, WsvMut::RleDecRepeatDropped, WsvMut::RleDecNopDropped,
    WsvMut::CksumNamedDropped, WsvMut::CksumOpenRcDropped, WsvMut::PatchGateDropped,
];
impl WsvMut {
    pub fn tag(self) -> &'static str {
        match self {
            WsvMut::Clean => "clean",
            WsvMut::MmioIdDropped => "MmioIdDropped", WsvMut::MmioReadyDropped => "MmioReadyDropped",
            WsvMut::MmioCrc16InitDropped => "MmioCrc16InitDropped",
            WsvMut::MmioCrc32InitDropped => "MmioCrc32InitDropped",
            WsvMut::MmioFeed16Dropped => "MmioFeed16Dropped", WsvMut::MmioFeed32Dropped => "MmioFeed32Dropped",
            WsvMut::MmioFeedPosixDropped => "MmioFeedPosixDropped",
            WsvMut::MmioCtrlBitsDropped => "MmioCtrlBitsDropped", WsvMut::MmioMulDropped => "MmioMulDropped",
            WsvMut::MmioRemDropped => "MmioRemDropped", WsvMut::MmioDiv0ErrDropped => "MmioDiv0ErrDropped",
            WsvMut::MmioDiv0QDropped => "MmioDiv0QDropped", WsvMut::MmioEngineSelDropped => "MmioEngineSelDropped",
            WsvMut::MmioFinalPosixDropped => "MmioFinalPosixDropped",
            WsvMut::MmioFinal32Dropped => "MmioFinal32Dropped", WsvMut::MmioPut32Dropped => "MmioPut32Dropped",
            WsvMut::OffCrc16PolyDropped => "OffCrc16PolyDropped",
            WsvMut::OffCrc32PolyDropped => "OffCrc32PolyDropped",
            WsvMut::OffCrc32ReflectDropped => "OffCrc32ReflectDropped",
            WsvMut::OffPosixPolyDropped => "OffPosixPolyDropped", WsvMut::OffPosixMsbDropped => "OffPosixMsbDropped",
            WsvMut::OffMathWideDropped => "OffMathWideDropped", WsvMut::OffCrcMinLenDropped => "OffCrcMinLenDropped",
            WsvMut::OffCrcFreshDropped => "OffCrcFreshDropped", WsvMut::OffAvailCapDropped => "OffAvailCapDropped",
            WsvMut::OffAvailSlotDropped => "OffAvailSlotDropped", WsvMut::OffAvailBaseDropped => "OffAvailBaseDropped",
            WsvMut::OffAvailIdDropped => "OffAvailIdDropped", WsvMut::SvcMinChunkDropped => "SvcMinChunkDropped",
            WsvMut::SvcLenLoDropped => "SvcLenLoDropped", WsvMut::SvcOnDeviceDropped => "SvcOnDeviceDropped",
            WsvMut::SvcFeedDropped => "SvcFeedDropped", WsvMut::SvcFinishBytesDropped => "SvcFinishBytesDropped",
            WsvMut::SvcSwFinalDropped => "SvcSwFinalDropped", WsvMut::SvcExecStartDropped => "SvcExecStartDropped",
            WsvMut::SvcCogsWorthwhileDropped => "SvcCogsWorthwhileDropped",
            WsvMut::SvcCogsLenDropped => "SvcCogsLenDropped", WsvMut::SvcCogsEnableDropped => "SvcCogsEnableDropped",
            WsvMut::SvcCogsOpenDropped => "SvcCogsOpenDropped", WsvMut::SvcShaFallbackDropped => "SvcShaFallbackDropped",
            WsvMut::RleEncRunDropped => "RleEncRunDropped", WsvMut::RleEncFlushLenDropped => "RleEncFlushLenDropped",
            WsvMut::RleEncFinishDropped => "RleEncFinishDropped", WsvMut::RleEncEdgeDropped => "RleEncEdgeDropped",
            WsvMut::RleDecRepeatDropped => "RleDecRepeatDropped", WsvMut::RleDecNopDropped => "RleDecNopDropped",
            WsvMut::CksumNamedDropped => "CksumNamedDropped", WsvMut::CksumOpenRcDropped => "CksumOpenRcDropped",
            WsvMut::PatchGateDropped => "PatchGateDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            WsvMut::Clean => "clean",
            WsvMut::MmioIdDropped | WsvMut::MmioReadyDropped | WsvMut::MmioCrc16InitDropped
            | WsvMut::MmioCrc32InitDropped | WsvMut::MmioFeed16Dropped | WsvMut::MmioFeed32Dropped
            | WsvMut::MmioFeedPosixDropped | WsvMut::MmioCtrlBitsDropped | WsvMut::MmioMulDropped
            | WsvMut::MmioRemDropped | WsvMut::MmioDiv0ErrDropped | WsvMut::MmioDiv0QDropped
            | WsvMut::MmioEngineSelDropped | WsvMut::MmioFinalPosixDropped
            | WsvMut::MmioFinal32Dropped | WsvMut::MmioPut32Dropped => "mmio",
            WsvMut::OffCrc16PolyDropped | WsvMut::OffCrc32PolyDropped
            | WsvMut::OffCrc32ReflectDropped | WsvMut::OffPosixPolyDropped
            | WsvMut::OffPosixMsbDropped | WsvMut::OffMathWideDropped
            | WsvMut::OffCrcMinLenDropped | WsvMut::OffCrcFreshDropped
            | WsvMut::OffAvailCapDropped | WsvMut::OffAvailSlotDropped
            | WsvMut::OffAvailBaseDropped | WsvMut::OffAvailIdDropped => "dispatch",
            WsvMut::SvcMinChunkDropped | WsvMut::SvcLenLoDropped | WsvMut::SvcOnDeviceDropped
            | WsvMut::SvcFeedDropped | WsvMut::SvcFinishBytesDropped | WsvMut::SvcSwFinalDropped
            | WsvMut::SvcExecStartDropped | WsvMut::SvcCogsWorthwhileDropped
            | WsvMut::SvcCogsLenDropped | WsvMut::SvcCogsEnableDropped
            | WsvMut::SvcCogsOpenDropped | WsvMut::SvcShaFallbackDropped => "service",
            WsvMut::RleEncRunDropped | WsvMut::RleEncFlushLenDropped | WsvMut::RleEncFinishDropped
            | WsvMut::RleEncEdgeDropped | WsvMut::RleDecRepeatDropped | WsvMut::RleDecNopDropped => "rle",
            WsvMut::CksumNamedDropped | WsvMut::CksumOpenRcDropped | WsvMut::PatchGateDropped => "wiring",
        }
    }
    fn index(self) -> usize {
        if self == WsvMut::Clean { return 0; }
        WSV_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
/// Replace every occurrence (both PackBits run emitters share one line).
fn all(src: &str, old: &str, new: &str) -> Result<String, String> {
    if !src.contains(old) {
        return Err(format!("anchor {old:?} missing"));
    }
    Ok(src.replace(old, new))
}

pub fn mutated(mode: WsvMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WsvMut::Clean, _) => Ok(src.to_string()),
        (WsvMut::MmioIdDropped, REL_MMIO_C) => one(src,
            "    m->regs[WPU_REG_ID] = WPU_ID_VALUE;",
            "    m->regs[WPU_REG_ID] = 0;"),
        (WsvMut::MmioReadyDropped, REL_MMIO_C) => one(src,
            "    m->regs[WPU_REG_STATUS] = WPU_STATUS_READY;",
            "    m->regs[WPU_REG_STATUS] = 0;"),
        (WsvMut::MmioCrc16InitDropped, REL_MMIO_C) => one(src,
            "    case WPU_OP_CRC16_INIT:\n        m->crc16 = 0xFFFF; m->crc_engine = 16; break;",
            "    case WPU_OP_CRC16_INIT:\n        m->crc16 = 0; m->crc_engine = 16; break;"),
        (WsvMut::MmioCrc32InitDropped, REL_MMIO_C) => one(src,
            "    case WPU_OP_CRC32_INIT:\n        m->crc32 = 0xFFFFFFFFu; m->crc_engine = 32; break;",
            "    case WPU_OP_CRC32_INIT:\n        m->crc32 = 0; m->crc_engine = 32; break;"),
        (WsvMut::MmioFeed16Dropped, REL_MMIO_C) => one(src,
            "    m->crc16 = wpu_sw_crc16_update(m->crc16, &byte, 1);",
            "    (void)byte;"),
        (WsvMut::MmioFeed32Dropped, REL_MMIO_C) => one(src,
            "    m->crc32 = wpu_sw_crc32_update(m->crc32, &byte, 1);",
            "    (void)byte;"),
        (WsvMut::MmioFeedPosixDropped, REL_MMIO_C) => one(src,
            "    m->crcposix = wpu_sw_crcposix_update(m->crcposix, &byte, 1);",
            "    (void)byte;"),
        (WsvMut::MmioCtrlBitsDropped, REL_MMIO_C) => one(src,
            "            mmio_exec(m, val & 0x07);",
            "            mmio_exec(m, (val >> 3) & 0x07);"),
        (WsvMut::MmioMulDropped, REL_MMIO_C) => one(src,
            "        put32(&m->regs[WPU_REG_R0], wpu_sw_mul32(a, b));",
            "        put32(&m->regs[WPU_REG_R0], a + b);"),
        (WsvMut::MmioRemDropped, REL_MMIO_C) => one(src,
            "        put32(&m->regs[WPU_REG_B0], rem);   /* remainder reuses B */",
            "        put32(&m->regs[WPU_REG_B0], q);     /* remainder reuses B */"),
        (WsvMut::MmioDiv0ErrDropped, REL_MMIO_C) => one(src,
            "        if (b == 0)\n            m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;",
            "        if (b != 0)\n            m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;"),
        (WsvMut::MmioDiv0QDropped, REL_MMIO_C) => one(src,
            "    if (b == 0) { *rem = a; return 0xFFFFFFFFu; }",
            "    if (b == 0) { *rem = a; return 0; }"),
        (WsvMut::MmioEngineSelDropped, REL_MMIO_C) => one(src,
            "        if (m->crc_engine == 16)",
            "        if (m->crc_engine == 32)"),
        (WsvMut::MmioFinalPosixDropped, REL_MMIO_C) => one(src,
            "            put32(&m->regs[WPU_REG_R0], ~m->crcposix);",
            "            put32(&m->regs[WPU_REG_R0], m->crcposix);"),
        (WsvMut::MmioFinal32Dropped, REL_MMIO_C) => one(src,
            "            put32(&m->regs[WPU_REG_R0], m->crc32 ^ 0xFFFFFFFFu);",
            "            put32(&m->regs[WPU_REG_R0], m->crc32);"),
        (WsvMut::MmioPut32Dropped, REL_MMIO_C) => one(src,
            "    p[0] = (uint8_t)v;         p[1] = (uint8_t)(v >> 8);\n    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);",
            "    p[3] = (uint8_t)v;         p[2] = (uint8_t)(v >> 8);\n    p[1] = (uint8_t)(v >> 16); p[0] = (uint8_t)(v >> 24);"),
        (WsvMut::OffCrc16PolyDropped, REL_OFFLOAD_C) => one(src,
            "            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021)",
            "            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1020)"),
        (WsvMut::OffCrc32PolyDropped, REL_OFFLOAD_C) => one(src,
            "            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320UL : (crc >> 1);",
            "            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88321UL : (crc >> 1);"),
        (WsvMut::OffCrc32ReflectDropped, REL_OFFLOAD_C) => one(src,
            "            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320UL : (crc >> 1);",
            "            crc = (crc & 2) ? (crc >> 1) ^ 0xEDB88320UL : (crc >> 1);"),
        (WsvMut::OffPosixPolyDropped, REL_OFFLOAD_C) => one(src,
            "            crc = (crc & 0x80000000UL) ? (crc << 1) ^ 0x04C11DB7UL : (crc << 1);",
            "            crc = (crc & 0x80000000UL) ? (crc << 1) ^ 0x04C11DB6UL : (crc << 1);"),
        (WsvMut::OffPosixMsbDropped, REL_OFFLOAD_C) => one(src,
            "        crc ^= (uint32_t)buf[i] << 24;",
            "        crc ^= (uint32_t)buf[i] << 16;"),
        (WsvMut::OffMathWideDropped, REL_OFFLOAD_C) => one(src,
            "    return (a > 0xFFFFu || b > 0xFFFFu);",
            "    return (a > 0xFFFFu && b > 0xFFFFu);"),
        (WsvMut::OffCrcMinLenDropped, REL_OFFLOAD_C) => one(src,
            "#define WPU_CRC_MIN_LEN 16",
            "#define WPU_CRC_MIN_LEN 15"),
        (WsvMut::OffCrcFreshDropped, REL_OFFLOAD_C) => one(src,
            "        if (crc == 0xFFFF) {",
            "        if (1) {"),
        (WsvMut::OffAvailCapDropped, REL_OFFLOAD_C) => one(src,
            "    if (maux_hw_has(&hw, MAUX_CAP_WPU))\n        return 1;",
            "    if (0)\n        return 1;"),
        (WsvMut::OffAvailSlotDropped, REL_OFFLOAD_C) => one(src,
            "    return maux_hw_slot_of(&hw, MAUX_HW_SLOT_WPU) >= 0;",
            "    return maux_hw_slot_of(&hw, MAUX_HW_SLOT_WPU) >= 1;"),
        (WsvMut::OffAvailBaseDropped, REL_OFFLOAD_C) => one(src,
            "    if (!wpu_mmio_base())\n        return 0;",
            "    if (0)\n        return 0;"),
        (WsvMut::OffAvailIdDropped, REL_OFFLOAD_C) => one(src,
            "        wpu_reg_read(WPU_R_ID) == 0x57) {\n        wr32(WPU_R_A0, a); wr32(WPU_R_B0, b);\n        exec(WPU_OP_MUL);",
            "        wpu_reg_read(WPU_R_ID) == 0x58) {\n        wr32(WPU_R_A0, a); wr32(WPU_R_B0, b);\n        exec(WPU_OP_MUL);"),
        (WsvMut::SvcMinChunkDropped, REL_SVC_C) => one(src,
            "#define SVC_MIN_CHUNK     16",
            "#define SVC_MIN_CHUNK     8"),
        (WsvMut::SvcLenLoDropped, REL_SVC_C) => one(src,
            "    ctx->len_lo += (uint32_t)len;",
            "    ctx->len_lo += 1u;"),
        (WsvMut::SvcOnDeviceDropped, REL_SVC_C) => one(src,
            "            ctx->on_device = 1;\n            ctx->started = 1;",
            "            ctx->on_device = 0;\n            ctx->started = 1;"),
        (WsvMut::SvcFeedDropped, REL_SVC_C) => one(src,
            "        for (i = 0; i < len; ++i)\n            wpu_reg_write(SVC_R_FEED, buf[i]);\n        return;",
            "        for (i = 0; i < len; ++i)\n            ;\n        return;"),
        (WsvMut::SvcFinishBytesDropped, REL_SVC_C) => one(src,
            "        while (lo) {\n            wpu_reg_write(SVC_R_FEED, (uint8_t)lo);\n            lo >>= 8;\n        }",
            "        while (lo) {\n            wpu_reg_write(SVC_R_FEED, (uint8_t)(lo >> 8));\n            lo >>= 8;\n        }"),
        (WsvMut::SvcSwFinalDropped, REL_SVC_C) => one(src,
            "    return ~ctx->crc;\n}",
            "    return ctx->crc;\n}"),
        (WsvMut::SvcExecStartDropped, REL_SVC_C) => one(src,
            "    wpu_reg_write(SVC_R_CTRL, (uint8_t)(0x80u | op));",
            "    wpu_reg_write(SVC_R_CTRL, (uint8_t)op);"),
        (WsvMut::SvcCogsWorthwhileDropped, REL_SVC_C) => one(src,
            "        cogs_aq_hash_worthwhile(1, (unsigned)len)) {",
            "        1) {"),
        (WsvMut::SvcCogsLenDropped, REL_SVC_C) => one(src,
            "    if (len <= 0xFFFFu && maux_wpu_svc_cogs() &&",
            "    if (len < 0xFFFFu && maux_wpu_svc_cogs() &&"),
        (WsvMut::SvcCogsEnableDropped, REL_SVC_C) => one(src,
            "    if (len <= 0xFFFFu && maux_wpu_svc_cogs() &&",
            "    if (len <= 0xFFFFu && 1 &&"),
        (WsvMut::SvcCogsOpenDropped, REL_SVC_C) => one(src,
            "if (cogs_open_default(&aq, &port, 0) == 0 &&",
            "if (cogs_open_default(&aq, &port, 0) != 0 &&"),
        (WsvMut::SvcShaFallbackDropped, REL_SVC_C) => one(src,
            "    wpu_sha256_sw(buf, len, md);\n}",
            "    memset(md, 0, 32);\n}"),
        (WsvMut::RleEncRunDropped, REL_SVC_C) => all(src,
            "ctx->emit(ctx->ud, (uint8_t)(257u - run));",
            "ctx->emit(ctx->ud, (uint8_t)(256u - run));"),
        (WsvMut::RleEncFlushLenDropped, REL_SVC_C) => one(src,
            "    ctx->emit(ctx->ud, (uint8_t)(n - 1));",
            "    ctx->emit(ctx->ud, (uint8_t)n);"),
        (WsvMut::RleEncFinishDropped, REL_SVC_C) => one(src,
            "    if (ctx->litlen)\n        rle_flush_lit(ctx, ctx->litlen);",
            "    if (0)\n        rle_flush_lit(ctx, ctx->litlen);"),
        (WsvMut::RleEncEdgeDropped, REL_SVC_C) => one(src,
            "        if (ctx->litlen == 128) {",
            "        if (ctx->litlen == 127) {"),
        (WsvMut::RleDecRepeatDropped, REL_SVC_C) => one(src,
            "            int n = -ctx->left;",
            "            int n = ctx->left;"),
        (WsvMut::RleDecNopDropped, REL_SVC_C) => one(src,
            "            if (h == 0x80)\n                continue;               /* NOP */",
            "            if (h == 0x81)\n                continue;               /* NOP */"),
        (WsvMut::CksumNamedDropped, REL_CKSUM) => one(src,
            "    if (named)\n        printf(\" %s\", name);",
            "    if (0)\n        printf(\" %s\", name);"),
        (WsvMut::CksumOpenRcDropped, REL_CKSUM) => one(src,
            "            fprintf(stderr, \"cksum: cannot open %s\\n\", argv[i]);\n            rc = 1;",
            "            fprintf(stderr, \"cksum: cannot open %s\\n\", argv[i]);\n            rc = 0;"),
        (WsvMut::PatchGateDropped, REL_PATCH) => one(src,
            "+	if (got <= COGS_HASH_AQ_MAX && maux_offload_enabled() &&\n+	    cogs_sha256(cogssha_buf, got, md) == 0)",
            "+	if (got <= COGS_HASH_AQ_MAX &&\n+	    cogs_sha256(cogssha_buf, got, md) == 0)"),
        _ => Ok(src.to_string()),
    }
}

// ---- build ----------------------------------------------------------------
struct WsvBuild { f: WsvFlags, mask: [u32; 3] }

fn flag_of(v: bool, bit: u32) -> u32 { if v { bit } else { 0 } }

fn build_at(tree: &Path, mode: WsvMut) -> Result<WsvBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let mmio_c = src(REL_MMIO_C)?;
    let off_c = src(REL_OFFLOAD_C)?;
    let svc_c = src(REL_SVC_C)?;
    let cksum = src(REL_CKSUM)?;
    let patch = src(REL_PATCH)?;
    let _ = src(REL_MMIO_H)?;
    let _ = src(REL_WPU_H)?;
    let _ = src(REL_WPU_SVC_H)?;
    let f = WsvFlags {
        mmio_id: mmio_c.contains("m->regs[WPU_REG_ID] = WPU_ID_VALUE;"),
        mmio_ready: mmio_c.contains("m->regs[WPU_REG_STATUS] = WPU_STATUS_READY;"),
        mmio_crc16_init: mmio_c.contains("m->crc16 = 0xFFFF;"),
        mmio_crc32_init: mmio_c.contains("m->crc32 = 0xFFFFFFFFu;"),
        mmio_crc16_init_op: mmio_c.contains("case WPU_OP_CRC16_INIT:\n        m->crc16 = 0xFFFF; m->crc_engine = 16; break;"),
        mmio_crc32_init_op: mmio_c.contains("case WPU_OP_CRC32_INIT:\n        m->crc32 = 0xFFFFFFFFu; m->crc_engine = 32; break;"),
        mmio_feed16: mmio_c.contains("m->crc16 = wpu_sw_crc16_update(m->crc16, &byte, 1);"),
        mmio_feed32: mmio_c.contains("m->crc32 = wpu_sw_crc32_update(m->crc32, &byte, 1);"),
        mmio_feed_posix: mmio_c.contains("m->crcposix = wpu_sw_crcposix_update(m->crcposix, &byte, 1);"),
        mmio_ctrl_op_bits: mmio_c.contains("mmio_exec(m, val & 0x07);"),
        mmio_mul: mmio_c.contains("put32(&m->regs[WPU_REG_R0], wpu_sw_mul32(a, b));"),
        mmio_rem: mmio_c.contains("put32(&m->regs[WPU_REG_B0], rem);"),
        mmio_div0_err: mmio_c.contains("if (b == 0)\n            m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;"),
        mmio_div0_q: mmio_c.contains("if (b == 0) { *rem = a; return 0xFFFFFFFFu; }"),
        mmio_engine_sel: mmio_c.contains("if (m->crc_engine == 16)"),
        mmio_final_posix: mmio_c.contains("put32(&m->regs[WPU_REG_R0], ~m->crcposix);"),
        mmio_final32: mmio_c.contains("put32(&m->regs[WPU_REG_R0], m->crc32 ^ 0xFFFFFFFFu);"),
        mmio_put32: mmio_c.contains("p[0] = (uint8_t)v;"),
        off_crc16_poly: off_c.contains("^ 0x1021)"),
        off_crc32_poly: off_c.contains("^ 0xEDB88320UL : (crc >> 1);"),
        off_crc32_reflect: off_c.contains("crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320UL"),
        off_posix_poly: off_c.contains("^ 0x04C11DB7UL"),
        off_posix_msb: off_c.contains("crc ^= (uint32_t)buf[i] << 24;"),
        off_math_wide: off_c.contains("return (a > 0xFFFFu || b > 0xFFFFu);"),
        off_crc_min_len: off_c.contains("#define WPU_CRC_MIN_LEN 16"),
        off_crc_fresh: off_c.contains("if (crc == 0xFFFF) {"),
        off_avail_cap: off_c.contains("if (maux_hw_has(&hw, MAUX_CAP_WPU))\n        return 1;"),
        off_avail_slot: off_c.contains("return maux_hw_slot_of(&hw, MAUX_HW_SLOT_WPU) >= 0;"),
        off_avail_base: off_c.contains("if (!wpu_mmio_base())\n        return 0;"),
        off_avail_id: off_c.contains("wpu_reg_read(WPU_R_ID) == 0x57) {\n        wr32(WPU_R_A0, a); wr32(WPU_R_B0, b);\n        exec(WPU_OP_MUL);"),
        svc_min_chunk: svc_c.contains("#define SVC_MIN_CHUNK     16"),
        svc_len_lo: svc_c.contains("ctx->len_lo += (uint32_t)len;"),
        svc_on_device: svc_c.contains("ctx->on_device = 1;\n            ctx->started = 1;"),
        svc_feed: svc_c.contains("wpu_reg_write(SVC_R_FEED, buf[i]);\n        return;"),
        svc_finish_bytes: svc_c.contains("wpu_reg_write(SVC_R_FEED, (uint8_t)lo);"),
        svc_sw_final: svc_c.contains("return ~ctx->crc;\n}"),
        svc_exec_start: svc_c.contains("wpu_reg_write(SVC_R_CTRL, (uint8_t)(0x80u | op));"),
        svc_cogs_worthwhile: svc_c.contains("cogs_aq_hash_worthwhile(1, (unsigned)len)) {"),
        svc_cogs_len: svc_c.contains("if (len <= 0xFFFFu && maux_wpu_svc_cogs() &&"),
        svc_cogs_enable: !svc_c.contains("&& 1 &&"),
        svc_cogs_open: svc_c.contains("cogs_open_default(&aq, &port, 0) == 0 &&"),
        svc_sha_fallback: svc_c.contains("wpu_sha256_sw(buf, len, md);\n}"),
        rle_enc_run: svc_c.contains("ctx->emit(ctx->ud, (uint8_t)(257u - run));"),
        rle_enc_flush_len: svc_c.contains("ctx->emit(ctx->ud, (uint8_t)(n - 1));"),
        rle_enc_finish: svc_c.contains("if (ctx->litlen)\n        rle_flush_lit(ctx, ctx->litlen);"),
        rle_enc_edge: svc_c.contains("if (ctx->litlen == 128) {"),
        rle_dec_repeat: svc_c.contains("int n = -ctx->left;"),
        rle_dec_nop: svc_c.contains("if (h == 0x80)\n                continue;"),
        cksum_named: cksum.contains("if (named)\n        printf(\" %s\", name);"),
        cksum_open_rc: cksum.contains("cannot open %s\\n\", argv[i]);\n            rc = 1;"),
        patch_gate: patch.contains("+	if (got <= COGS_HASH_AQ_MAX && maux_offload_enabled() &&"),
    };
    let mask = [
        flag_of(f.cksum_named, 1) | flag_of(f.cksum_open_rc, 2),
        flag_of(f.patch_gate, 1),
        1,
    ];
    Ok(WsvBuild { f, mask })
}
fn build(mode: WsvMut) -> Result<WsvBuild, String> { build_at(&wsv_tree()?, mode) }
fn build_for_wsv(mode: WsvMut) -> Result<&'static WsvBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<WsvBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=WSV_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wsv_tree() {
        Ok(t) => wsv_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn wsv_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("wpu_mmio.h sha", crate::sha256::sha256_hex(&rd(REL_MMIO_H)) == WSP_MMIO_H_SHA),
        ("wpu_mmio.c sha", crate::sha256::sha256_hex(&rd(REL_MMIO_C)) == WSP_MMIO_C_SHA),
        ("wpu.h sha", crate::sha256::sha256_hex(&rd(REL_WPU_H)) == WSP_WPU_H_SHA),
        ("wpu_svc.h sha", crate::sha256::sha256_hex(&rd(REL_WPU_SVC_H)) == WSP_WPU_SVC_H_SHA),
        ("wpu_offload.c sha", crate::sha256::sha256_hex(&rd(REL_OFFLOAD_C)) == WSP_OFFLOAD_C_SHA),
        ("wpu_svc.c sha", crate::sha256::sha256_hex(&rd(REL_SVC_C)) == WSP_SVC_C_SHA),
        ("cksum.c sha", crate::sha256::sha256_hex(&rd(REL_CKSUM)) == WSP_CKSUM_SHA),
        ("0009 patch sha", crate::sha256::sha256_hex(&rd(REL_PATCH)) == WSP_PATCH_SHA),
    ];
    match build_at(tree, WsvMut::Clean) {
        Ok(_) => v.push(("build", true)),
        Err(e) => v.push(("build", e.is_empty())),
    }
    v
}

// ---- run ------------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WsvRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

pub fn run_wsv(case: &WsvCase, mode: WsvMut) -> Result<WsvRun, String> {
    if !pins_ok() { return Err("wpu_mmio_and_svc_offload_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_mmio_and_svc_offload_contract: case out of support".into()); }
    let build = build_for_wsv(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, &build.mask, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("wsv:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WsvRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_wsv_clean(case: &WsvCase, _mutate: bool) -> Result<WsvRun, String> { run_wsv(case, WsvMut::Clean) }
pub fn wsv_witness_case() -> WsvCase { WsvCase { inputs: crate::case::wsv_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WsvMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn wsv_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wsv_audit_line(a: &WsvMutantAudit) -> String {
    format!("wsv: mutation {} killed={} sig={}", a.mutant, a.killed, wsv_sig_kind(&a.killed_by))
}
pub fn wsv_mutation_audit() -> Vec<WsvMutantAudit> {
    static A: OnceLock<Vec<WsvMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wsv_witness_case();
        WSV_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wsv(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WsvMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WsvMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wsv_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_wsv(&case, WsvMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wsv_mutation_audit();
        assert_eq!(audit.len(), WSV_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", wsv_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wsv:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
    #[test]
    fn software_and_mmio_agree() {
        let f = WsvFlags::clean();
        for (_, a, b) in WSV_OPS {
            let mut m = Wm::reset(&f);
            m.wr32(4, a, &f); m.wr32(8, b, &f);
            m.write(2, CTL_START | 1, &f);
            assert_eq!(m.rd32(12), a.wrapping_mul(b), "mmio mul {a}x{b}");
            m.write(2, CTL_START | 2, &f);
            let (q, r) = sw_divmod(a, b, &f);
            assert_eq!(m.rd32(12), q, "mmio div {a}/{b}");
            assert_eq!(m.rd32(8), r, "mmio rem {a}/{b}");
        }
        for pat in WSV_STREAMS {
            let mmio = {
                let mut m = Wm::reset(&f);
                m.write(2, CTL_START | 3, &f);
                for &b in pat { m.write(3, b, &f); }
                m.write(2, CTL_START | 5, &f);
                m.rd32(12) as u16
            };
            assert_eq!(mmio, sw_crc16(0xFFFF, pat, &f), "crc16 equivalence");
            let (v, _, eq) = {
                let env = WSV_ENVS[0];
                let (v, p) = disp_crc32(0xFFFF_FFFF, pat, env, &f);
                let _ = p;
                (v, 0, (v == sw_crc32(0xFFFF_FFFF, pat, &f)) as u8)
            };
            assert_eq!(eq, 1, "crc32 equivalence");
            let _ = v;
        }
        for pat in WSV_PATTERNS {
            let enc = rle_encode(pat, &f);
            assert_eq!(rle_decode(&enc, &f), pat.to_vec(), "rle round trip");
        }
    }
}
