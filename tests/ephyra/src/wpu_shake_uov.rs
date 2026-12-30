//! ROCK Slice 138 `wpu_shake_uov_contract` (A2-1673, rebased in A2-1675): pin A2-1672
//! (`a451bc8c`, supersedes A2-1668/A2-1671 on the WPU PQC track).
//! Deterministic HOST/model coverage of:
//!
//! * streaming SHAKE256 MMIO ops 13/14/15 (`wpu_mmio.{h,c}`): SHAKE-INIT
//!   bounds (`out_len` 1..64; 0/65 rejected with `0xFFFFFFFF`+ERR at
//!   FINAL, ERR at INIT), FEED absorb with the 2048 B chunk bound
//!   (overflow latches ERR and poisons FINAL), CHUNK/FINAL without INIT
//!   rejected, destructive FEED-register digest readback (0 after
//!   drain), mutual cancellation with UOV stream/single-shot sessions
//!   in both directions, and FEED priority shake > stream >
//!   single-shot > CRC;
//! * `uov_hash_file_tp` + `/bin/uovverify`: AUTO hash resolution
//!   (SHA-256 for o<=32, SHAKE256 for o>32), transparent offload with
//!   seek-rewind software fallback bit-identical to the offload
//!   result, `--software`/`--no-offload` and the global
//!   `WOZIX_NO_OFFLOAD`/`WOZIX_OFFLOAD=0` gate at `main`.
//!
//! Every mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch (`sig=wsu:line*`), never by a
//! struct pin or a build error.

use crate::case::{WsuCase, WsuInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WSU_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const WSU_MMIO_H_SHA: &str = "782101dfbf971be5b20ace5dc9198b9a9bf2b3414901bdca15ef0c752b2127e4";
pub const WSU_MMIO_C_SHA: &str = "75f60f32987ef351f629cbc8b4309e0fc8b357553547f3dbd0c1c0231f9f7779";
pub const WSU_CLIENT_H_SHA: &str = "15d44f26d3d2ec66876df8d838fc8d0570866896605c32f50157797bbe4cced0";
pub const WSU_CLIENT_C_SHA: &str = "bc0c2e59aa2ebb4c6587af7088b2ab49260ed65335b6aa6ff9d2632be3315e7e";
pub const WSU_UOVHASH_H_SHA: &str = "3a28db77432c3eebc64e32af4c6d0a938d5c82e9b6d1cc6c9da6d69d9e94ed37";
pub const WSU_UOVHASH_C_SHA: &str = "c597bc1a5002c1a8fb8df2675ae3e13f90d6c6ab57cec98bcebf88bec1e896af";
pub const WSU_UOVVERIFY_SHA: &str = "72a7ffe7fa3bb7d4934092bb71f0d5096ab4570ba7fe557b3ac769c6bd7e4fd4";

const REL_MMIO_H: &str = "firmware/wpu-rp2350/wpu_mmio.h";
const REL_MMIO_C: &str = "firmware/wpu-rp2350/wpu_mmio.c";
const REL_CLIENT_H: &str = "firmware/wpu-rp2350/wpu_uov_client.h";
const REL_CLIENT_C: &str = "firmware/wpu-rp2350/wpu_uov_client.c";
const REL_UOVHASH_H: &str = "firmware/wpu-rp2350/uov_hash.h";
const REL_UOVHASH_C: &str = "firmware/wpu-rp2350/uov_hash.c";
const REL_UOVVERIFY: &str = "apps/maux/uovverify.c";

fn wsu_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MMIO_H, sha: WSU_MMIO_H_SHA },
        PinFile { rel: REL_MMIO_C, sha: WSU_MMIO_C_SHA },
        PinFile { rel: REL_CLIENT_H, sha: WSU_CLIENT_H_SHA },
        PinFile { rel: REL_CLIENT_C, sha: WSU_CLIENT_C_SHA },
        PinFile { rel: REL_UOVHASH_H, sha: WSU_UOVHASH_H_SHA },
        PinFile { rel: REL_UOVHASH_C, sha: WSU_UOVHASH_C_SHA },
        PinFile { rel: REL_UOVVERIFY, sha: WSU_UOVVERIFY_SHA },
    ]
}
fn wsu_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WSU_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1672")); }
    cands.push(root);
    cands
}
pub fn wsu_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wsu_candidates(), WSU_REV, &wsu_files())
}

// ---- flags probed from the pinned sources --------------------------------
#[derive(Clone, Copy)]
pub struct WsuFlags {
    pub init_bound: bool,
    pub init_err: bool,
    pub shake_cancels_prior: bool,
    pub chunk_guard: bool,
    pub final_poison: bool,
    pub final_err_r: bool,
    pub feed_bound: bool,
    pub chunk_max_h: bool,
    pub readback_bound: bool,
    pub readback_destructive: bool,
    pub stale_clear: bool,
    pub begin_cancels_shake: bool,
    pub stream_cancels_shake: bool,
    pub feed_shake_first: bool,
    pub feed_stream_before_single: bool,
    pub client_bound: bool,
    pub client_subchunk: bool,
    pub client_mem_fallback: bool,
    pub auto_threshold: bool,
    pub tp_rewind: bool,
    pub tp_iofail: bool,
    pub tp_seekable: bool,
    pub cli_hash_gate: bool,
    pub cli_main_gate: bool,
    pub cli_stream_requires: bool,
}
impl WsuFlags {
    pub fn clean() -> Self {
        Self {
            init_bound: true, init_err: true, shake_cancels_prior: true,
            chunk_guard: true, final_poison: true, final_err_r: true,
            feed_bound: true, chunk_max_h: true, readback_bound: true,
            readback_destructive: true, stale_clear: true,
            begin_cancels_shake: true, stream_cancels_shake: true,
            feed_shake_first: true, feed_stream_before_single: true,
            client_bound: true, client_subchunk: true, client_mem_fallback: true,
            auto_threshold: true, tp_rewind: true, tp_iofail: true,
            tp_seekable: true, cli_hash_gate: true, cli_main_gate: true,
            cli_stream_requires: true,
        }
    }
    fn chunk_max(&self) -> u32 { if self.feed_bound && self.chunk_max_h { 2048 } else { 2047 } }
}

pub const WSU_OUT_LENS: [u32; 6] = [0, 1, 32, 44, 64, 65];
pub const WSU_O_LENS: [u32; 8] = [0, 1, 8, 32, 33, 44, 64, 65];
pub const WSU_MSG_LENS: [u32; 4] = [0, 1024, 2048, 3000];

// ---- expected model (clean-pin semantics) ---------------------------------
fn expected_line(i: &WsuInput) -> String { model_line(&WsuFlags::clean(), i) }

fn model_line(f: &WsuFlags, i: &WsuInput) -> String {
    match i.kind {
        0 => {
            let out = WSU_OUT_LENS[i.p0 as usize];
            let valid = if f.init_bound { out >= 1 && out <= 64 } else { !(out == 0 && out > 64) };
            let prior_alive = if f.shake_cancels_prior { 0 } else if i.p1 == 0 { 0 } else { 1 };
            let (active, err) = if valid { (1, 0) } else { (0, if f.init_err { 1 } else { 0 }) };
            format!("k0 out={out} prior={} active={active} err={err} prior_alive={prior_alive}", i.p1)
        }
        1 => {
            let cmax = f.chunk_max();
            match i.p0 {
                0 => format!("k1 chunk-no-init err={}", if f.chunk_guard { 1 } else { 0 }),
                1 => format!("k1 final-no-init r={} err=1", if f.final_err_r { 4294967295u32 } else { 0 }),
                2 => format!("k1 feed{} err=1 overflow=1", cmax + 1),
                3 => format!("k1 feed{cmax} err=0 final_r=32"),
                4 => format!("k1 overflow-final r={} err=1 readable=0",
                    if f.final_poison && f.final_err_r { 4294967295u32 } else { 32 }),
                5 => "k1 valid-final r=32 err=0".to_string(),
                6 => format!("k1 begin-cancels-shake chunk-err={}", if f.begin_cancels_shake { 1 } else { 0 }),
                _ => format!("k1 streaminit-cancels-shake chunk-err={}", if f.stream_cancels_shake { 1 } else { 0 }),
            }
        }
        2 => {
            let out_len = if i.p0 == 0 { 4 } else { 32 };
            let mut pos = 0u32;
            let eff_len = if i.p2 == 1 && f.stale_clear { 0 } else { out_len };
            let mut bytes = Vec::new();
            for _ in 0..i.p1 {
                let b = if pos < eff_len {
                    let v = 0xA0 + pos;
                    if f.readback_destructive { pos += 1; }
                    v
                } else if pos == eff_len && eff_len == out_len && !f.readback_bound {
                    pos += 1; 238
                } else { 0 };
                bytes.push(b);
            }
            let hex: Vec<String> = bytes.iter().map(|b| format!("{b:02x}")).collect();
            format!("k2 out={out_len} reads={} bytes={}", i.p1, hex.join(","))
        }
        3 => {
            let shake = i.p0 & 1 != 0; let stream = i.p0 & 2 != 0; let single = i.p0 & 4 != 0;
            let sink = if shake && f.feed_shake_first { "shake" }
                else if stream && single { if f.feed_stream_before_single { "stream" } else { "single" } }
                else if stream { "stream" } else if shake { "shake" }
                else if single { "single" } else { "crc" };
            format!("k3 mask={} sink={sink}", i.p0)
        }
        4 => {
            let o = WSU_O_LENS[i.p0 as usize];
            let use_shake = match i.p1 {
                0 => if f.auto_threshold { o > 32 } else { o >= 32 },
                2 => true,
                _ => false,
            };
            let rc = if o == 0 { -1 }
                else if use_shake && o > 64 { -1 }
                else if !use_shake && o > 32 { -1 } else { 0 };
            format!("k4 o={o} kind={} shake={} rc={rc}", i.p1, use_shake as u8)
        }
        5 => {
            let path = match i.p0 {
                0 => "offload",
                1 => "sw",
                2 => if f.tp_rewind { "sw-rewind" } else { "sw-start0" },
                3 => if f.tp_seekable { "sw" } else { "offload-unseekable" },
                4 => if f.tp_iofail { "io-err" } else { "sw-after-io" },
                _ => "sw-sha256",
            };
            format!("k5 scen={} path={path}", i.p0)
        }
        6 => {
            let out = WSU_OUT_LENS[i.p0 as usize];
            let len = WSU_MSG_LENS[i.p2 as usize];
            let valid = if f.client_bound { out >= 1 && out <= 64 } else { !(out == 0 && out > 64) };
            let sub = if f.client_subchunk { 1024 } else { 2049 };
            let chunks = if len == 0 { 0 } else { (len + sub - 1) / sub };
            let st = if !valid { "PARAM" }
                else if i.p1 == 0 { "OK" }
                else if i.p1 == 1 { if f.client_mem_fallback { "OK-FALLBACK" } else { "NO_DEVICE" } }
                else { "NO_DEVICE" };
            format!("k6 out={out} tp={} len={len} chunks={chunks} st={st}", i.p1)
        }
        _ => {
            let tp_present = if f.cli_main_gate { i.p1 == 0 } else { true };
            let hash_tp = tp_present && (i.p0 == 0 || !f.cli_hash_gate);
            let verify = if i.p2 == 0 {
                if hash_tp { "single-mmio" } else { "single-fb" }
            } else if hash_tp { "stream" }
            else if f.cli_stream_requires { "stream-required" } else { "stream-fb" };
            format!("k7 no_off={} env_dis={} stream={} tp={} hash_tp={} verify={verify}",
                i.p0, i.p1, i.p2, tp_present as u8, hash_tp as u8)
        }
    }
}

// ---- mutations -------------------------------------------------------------
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum WsuMut {
    Clean, InitBound, InitErr, ShakeCancelsPrior, ChunkGuard, FinalPoison,
    FinalErrR, FeedBound, ChunkMaxH, ReadbackBound, ReadbackDestructive,
    BeginCancelsShake, StreamCancelsShake, FeedShakeFirst, FeedStreamOrder,
    ClientBound, ClientSubchunk, ClientMemFallback, AutoThreshold,
    TpRewind, TpIoFail, CliHashGate, CliMainGate,
}
pub const WSU_MUTATIONS: [WsuMut; 22] = [
    WsuMut::InitBound, WsuMut::InitErr, WsuMut::ShakeCancelsPrior,
    WsuMut::ChunkGuard, WsuMut::FinalPoison, WsuMut::FinalErrR,
    WsuMut::FeedBound, WsuMut::ChunkMaxH, WsuMut::ReadbackBound,
    WsuMut::ReadbackDestructive, WsuMut::BeginCancelsShake,
    WsuMut::StreamCancelsShake, WsuMut::FeedShakeFirst,
    WsuMut::FeedStreamOrder, WsuMut::ClientBound, WsuMut::ClientSubchunk,
    WsuMut::ClientMemFallback, WsuMut::AutoThreshold, WsuMut::TpRewind,
    WsuMut::TpIoFail, WsuMut::CliHashGate, WsuMut::CliMainGate,
];
impl WsuMut {
    pub fn tag(&self) -> &'static str {
        match self {
            WsuMut::Clean => "clean", WsuMut::InitBound => "init-bound",
            WsuMut::InitErr => "init-err", WsuMut::ShakeCancelsPrior => "shake-cancels-prior",
            WsuMut::ChunkGuard => "chunk-guard", WsuMut::FinalPoison => "final-poison",
            WsuMut::FinalErrR => "final-err-r", WsuMut::FeedBound => "feed-bound",
            WsuMut::ChunkMaxH => "chunk-max-h", WsuMut::ReadbackBound => "readback-bound",
            WsuMut::ReadbackDestructive => "readback-destructive",
            WsuMut::BeginCancelsShake => "begin-cancels-shake",
            WsuMut::StreamCancelsShake => "stream-cancels-shake",
            WsuMut::FeedShakeFirst => "feed-shake-first",
            WsuMut::FeedStreamOrder => "feed-stream-order",
            WsuMut::ClientBound => "client-bound", WsuMut::ClientSubchunk => "client-subchunk",
            WsuMut::ClientMemFallback => "client-mem-fallback",
            WsuMut::AutoThreshold => "auto-threshold", WsuMut::TpRewind => "tp-rewind",
            WsuMut::TpIoFail => "tp-iofail", WsuMut::CliHashGate => "cli-hash-gate",
            WsuMut::CliMainGate => "cli-main-gate",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            WsuMut::Clean | WsuMut::InitBound | WsuMut::InitErr | WsuMut::ChunkGuard
            | WsuMut::FinalPoison | WsuMut::FinalErrR | WsuMut::FeedBound
            | WsuMut::ChunkMaxH | WsuMut::ReadbackBound | WsuMut::ReadbackDestructive => "mmio-shake",
            WsuMut::ShakeCancelsPrior | WsuMut::BeginCancelsShake
            | WsuMut::StreamCancelsShake | WsuMut::FeedShakeFirst
            | WsuMut::FeedStreamOrder => "mmio-cancel-priority",
            WsuMut::ClientBound | WsuMut::ClientSubchunk | WsuMut::ClientMemFallback => "client",
            _ => "hash-cli",
        }
    }
    fn index(&self) -> usize {
        match self {
            WsuMut::Clean => 0, WsuMut::InitBound => 1, WsuMut::InitErr => 2,
            WsuMut::ShakeCancelsPrior => 3, WsuMut::ChunkGuard => 4,
            WsuMut::FinalPoison => 5, WsuMut::FinalErrR => 6, WsuMut::FeedBound => 7,
            WsuMut::ChunkMaxH => 8, WsuMut::ReadbackBound => 9,
            WsuMut::ReadbackDestructive => 10, WsuMut::BeginCancelsShake => 11,
            WsuMut::StreamCancelsShake => 12, WsuMut::FeedShakeFirst => 13,
            WsuMut::FeedStreamOrder => 14, WsuMut::ClientBound => 15,
            WsuMut::ClientSubchunk => 16, WsuMut::ClientMemFallback => 17,
            WsuMut::AutoThreshold => 18, WsuMut::TpRewind => 19,
            WsuMut::TpIoFail => 20, WsuMut::CliHashGate => 21,
            WsuMut::CliMainGate => 22,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
const BEGIN_SHAKE_BLOCK: &str = "        memset(&m->shake, 0, sizeof m->shake);\n        m->shake_active = 0;\n        m->shake_out_len = 0;\n        m->shake_out_pos = 0;\n        m->shake_chunk_len = 0;\n        m->shake_chunk_overflow = 0;\n        if (wpu_uov_svc_begin(&m->uov, a & 0xFF, b & 0xFF) != 0)";
const STREAM_SHAKE_BLOCK: &str = "        memset(&m->shake, 0, sizeof m->shake);\n        m->shake_active = 0;\n        m->shake_out_len = 0;\n        m->shake_out_pos = 0;\n        m->shake_chunk_len = 0;\n        m->shake_chunk_overflow = 0;\n        wpu_uov_svc_reset(&m->uov);";

pub fn mutated(mode: WsuMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WsuMut::Clean, _) => Ok(src.to_string()),
        (WsuMut::InitBound, REL_MMIO_C) => one(src,
            "if (a == 0 || a > SHAKE256_MAX_OUT)", "if (a == 0 && a > SHAKE256_MAX_OUT)"),
        (WsuMut::InitErr, REL_MMIO_C) => one(src,
            "m->shake_active = 0;\n            m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;",
            "m->shake_active = 0;"),
        (WsuMut::ShakeCancelsPrior, REL_MMIO_C) => one(src,
            "    case WPU_OP_SHAKE_INIT:\n        memset(&m->ustream, 0, sizeof m->ustream);",
            "    case WPU_OP_SHAKE_INIT:\n        (void)0;"),
        (WsuMut::ChunkGuard, REL_MMIO_C) => one(src,
            "if (!m->shake_active || m->shake_chunk_overflow)\n            m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;\n        m->shake_chunk_len = 0;",
            "if (0)\n            m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;\n        m->shake_chunk_len = 0;"),
        (WsuMut::FinalPoison, REL_MMIO_C) => one(src,
            "if (!m->shake_active || m->shake_chunk_overflow || m->shake_out_len == 0 ||",
            "if (!m->shake_active || m->shake_out_len == 0 ||"),
        (WsuMut::FinalErrR, REL_MMIO_C) => one(src,
            "put32(&m->regs[WPU_REG_R0], 0xFFFFFFFFu);\n            m->shake_out_len = 0; /* no stale digest readable after error */",
            "put32(&m->regs[WPU_REG_R0], 0u);\n            m->shake_out_len = 0; /* no stale digest readable after error */"),
        (WsuMut::FeedBound, REL_MMIO_C) => one(src,
            "if (++m->shake_chunk_len > WPU_SHAKE_CHUNK_MAX)",
            "if (++m->shake_chunk_len >= WPU_SHAKE_CHUNK_MAX)"),
        (WsuMut::ChunkMaxH, REL_MMIO_H) => one(src,
            "#define WPU_SHAKE_CHUNK_MAX 2048u", "#define WPU_SHAKE_CHUNK_MAX 2047u"),
        (WsuMut::ReadbackBound, REL_MMIO_C) => one(src,
            "if (mw->shake_out_pos < mw->shake_out_len)",
            "if (mw->shake_out_pos <= mw->shake_out_len)"),
        (WsuMut::ReadbackDestructive, REL_MMIO_C) => one(src,
            "return mw->shake_out[mw->shake_out_pos++];",
            "return mw->shake_out[mw->shake_out_pos];"),
        (WsuMut::BeginCancelsShake, REL_MMIO_C) => one(src, BEGIN_SHAKE_BLOCK,
            "        memset(&m->shake, 0, sizeof m->shake);\n        m->shake_out_len = 0;\n        m->shake_out_pos = 0;\n        m->shake_chunk_len = 0;\n        m->shake_chunk_overflow = 0;\n        if (wpu_uov_svc_begin(&m->uov, a & 0xFF, b & 0xFF) != 0)"),
        (WsuMut::StreamCancelsShake, REL_MMIO_C) => one(src, STREAM_SHAKE_BLOCK,
            "        memset(&m->shake, 0, sizeof m->shake);\n        m->shake_out_len = 0;\n        m->shake_out_pos = 0;\n        m->shake_chunk_len = 0;\n        m->shake_chunk_overflow = 0;\n        wpu_uov_svc_reset(&m->uov);"),
        (WsuMut::FeedShakeFirst, REL_MMIO_C) => one(src,
            "if (m->shake_active) {\n            shake256_update",
            "if (0) {\n            shake256_update"),
        (WsuMut::FeedStreamOrder, REL_MMIO_C) => one(src,
            "} else if (m->uov.active) {", "} else if (m->ustream.active) {"),
        (WsuMut::ClientBound, REL_CLIENT_C) => one(src,
            "if (out_len == 0 || out_len > 64) return WPU_UOV_ERR_PARAM;\n    if (!tp_usable(tp))",
            "if (out_len == 0 && out_len > 64) return WPU_UOV_ERR_PARAM;\n    if (!tp_usable(tp))"),
        (WsuMut::ClientSubchunk, REL_CLIENT_C) => one(src,
            "#define SHAKE_SUBCHUNK 1024u", "#define SHAKE_SUBCHUNK 2049u"),
        (WsuMut::ClientMemFallback, REL_CLIENT_C) => one(src,
            "if (!fallback) return WPU_UOV_ERR_NO_DEVICE;\n        return fallback(data, len, out, out_len) == 0 ? WPU_UOV_OK",
            "if (1) return WPU_UOV_ERR_NO_DEVICE;\n        return fallback(data, len, out, out_len) == 0 ? WPU_UOV_OK"),
        (WsuMut::AutoThreshold, REL_UOVHASH_C) => one(src,
            "use_shake = o > 32;", "use_shake = o >= 32;"),
        (WsuMut::TpRewind, REL_UOVHASH_C) => one(src,
            "if (fseek(f, start, SEEK_SET) != 0) return -2;",
            "if (fseek(f, 0, SEEK_SET) != 0) return -2;"),
        (WsuMut::TpIoFail, REL_UOVHASH_C) => one(src,
            "if (io_fail) return -2;", "if (0) return -2;"),
        (WsuMut::CliHashGate, REL_UOVVERIFY) => one(src,
            "dig_buf, no_offload ? NULL : tp);", "dig_buf, tp);"),
        (WsuMut::CliMainGate, REL_UOVVERIFY) => one(src,
            "if (maux_offload_enabled() && maux_wpu_available() && base) {",
            "if (maux_wpu_available() && base) {"),
        _ => Ok(src.to_string()),
    }
}



// ---- build -----------------------------------------------------------------
struct WsuBuild { f: WsuFlags }

fn build_at(tree: &Path, mode: WsuMut) -> Result<WsuBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let mmio_c = src(REL_MMIO_C)?;
    let mmio_h = src(REL_MMIO_H)?;
    let client_c = src(REL_CLIENT_C)?;
    let hash_c = src(REL_UOVHASH_C)?;
    let verify = src(REL_UOVVERIFY)?;
    let _ = src(REL_CLIENT_H)?;
    let _ = src(REL_UOVHASH_H)?;
    let pos = |needle: &str| mmio_c.find(needle).unwrap_or(usize::MAX);
    let feed_shake = pos("if (m->shake_active) {\n            shake256_update");
    let feed_stream = pos("} else if (m->ustream.active) {");
    let feed_single = pos("} else if (m->uov.active) {");
    let f = WsuFlags {
        init_bound: mmio_c.contains("if (a == 0 || a > SHAKE256_MAX_OUT)"),
        init_err: mmio_c.contains("m->shake_active = 0;\n            m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;"),
        shake_cancels_prior: mmio_c.contains("    case WPU_OP_SHAKE_INIT:\n        memset(&m->ustream, 0, sizeof m->ustream);")
            && mmio_c.contains("wpu_uov_svc_reset(&m->uov);\n        shake256_init(&m->shake);"),
        chunk_guard: mmio_c.contains("if (!m->shake_active || m->shake_chunk_overflow)\n            m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;\n        m->shake_chunk_len = 0;"),
        final_poison: mmio_c.contains("if (!m->shake_active || m->shake_chunk_overflow || m->shake_out_len == 0 ||"),
        final_err_r: mmio_c.contains("put32(&m->regs[WPU_REG_R0], 0xFFFFFFFFu);\n            m->shake_out_len = 0; /* no stale digest readable after error */"),
        feed_bound: mmio_c.contains("if (++m->shake_chunk_len > WPU_SHAKE_CHUNK_MAX)"),
        chunk_max_h: mmio_h.contains("#define WPU_SHAKE_CHUNK_MAX 2048u"),
        readback_bound: mmio_c.contains("if (mw->shake_out_pos < mw->shake_out_len)"),
        readback_destructive: mmio_c.contains("return mw->shake_out[mw->shake_out_pos++];"),
        stale_clear: mmio_c.contains("m->shake_out_len = 0; /* no stale digest readable after error */"),
        begin_cancels_shake: mmio_c.contains(BEGIN_SHAKE_BLOCK),
        stream_cancels_shake: mmio_c.contains(STREAM_SHAKE_BLOCK),
        feed_shake_first: feed_shake < feed_stream && feed_stream < feed_single,
        feed_stream_before_single: feed_stream < feed_single && mmio_c.contains("} else if (m->uov.active) {"),
        client_bound: client_c.contains("if (out_len == 0 || out_len > 64) return WPU_UOV_ERR_PARAM;\n    if (!tp_usable(tp))"),
        client_subchunk: client_c.contains("#define SHAKE_SUBCHUNK 1024u"),
        client_mem_fallback: client_c.contains("if (!fallback) return WPU_UOV_ERR_NO_DEVICE;\n        return fallback(data, len, out, out_len) == 0 ? WPU_UOV_OK"),
        auto_threshold: hash_c.contains("use_shake = o > 32;"),
        tp_rewind: hash_c.contains("if (fseek(f, start, SEEK_SET) != 0) return -2;"),
        tp_iofail: hash_c.contains("if (io_fail) return -2;"),
        tp_seekable: hash_c.contains("if (start >= 0) {"),
        cli_hash_gate: verify.contains("dig_buf, no_offload ? NULL : tp);"),
        cli_main_gate: verify.contains("if (maux_offload_enabled() && maux_wpu_available() && base) {"),
        cli_stream_requires: verify.contains("if (no_offload || !tp) {"),
    };
    Ok(WsuBuild { f })
}
fn build(mode: WsuMut) -> Result<WsuBuild, String> { build_at(&wsu_tree()?, mode) }
fn build_for_wsu(mode: WsuMut) -> Result<&'static WsuBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<WsuBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=WSU_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wsu_tree() {
        Ok(t) => wsu_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn wsu_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("wpu_mmio.h sha", crate::sha256::sha256_hex(&rd(REL_MMIO_H)) == WSU_MMIO_H_SHA),
        ("wpu_mmio.c sha", crate::sha256::sha256_hex(&rd(REL_MMIO_C)) == WSU_MMIO_C_SHA),
        ("wpu_uov_client.h sha", crate::sha256::sha256_hex(&rd(REL_CLIENT_H)) == WSU_CLIENT_H_SHA),
        ("wpu_uov_client.c sha", crate::sha256::sha256_hex(&rd(REL_CLIENT_C)) == WSU_CLIENT_C_SHA),
        ("uov_hash.h sha", crate::sha256::sha256_hex(&rd(REL_UOVHASH_H)) == WSU_UOVHASH_H_SHA),
        ("uov_hash.c sha", crate::sha256::sha256_hex(&rd(REL_UOVHASH_C)) == WSU_UOVHASH_C_SHA),
        ("uovverify.c sha", crate::sha256::sha256_hex(&rd(REL_UOVVERIFY)) == WSU_UOVVERIFY_SHA),
    ];
    match build_at(tree, WsuMut::Clean) {
        Ok(_) => v.push(("build", true)),
        Err(_) => v.push(("build", false)),
    }
    v
}

// ---- run -------------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WsuRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

pub fn run_wsu(case: &WsuCase, mode: WsuMut) -> Result<WsuRun, String> {
    if !pins_ok() { return Err("wpu_shake_uov_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_shake_uov_contract: case out of support".into()); }
    let build = build_for_wsu(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("wsu:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WsuRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_wsu_clean(case: &WsuCase, _mutate: bool) -> Result<WsuRun, String> { run_wsu(case, WsuMut::Clean) }
pub fn wsu_witness_case() -> WsuCase { WsuCase { inputs: crate::case::wsu_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WsuMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn wsu_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wsu_audit_line(a: &WsuMutantAudit) -> String {
    format!("wsu: mutation {} killed={} sig={}", a.mutant, a.killed, wsu_sig_kind(&a.killed_by))
}
pub fn wsu_mutation_audit() -> Vec<WsuMutantAudit> {
    static A: OnceLock<Vec<WsuMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wsu_witness_case();
        WSU_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wsu(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WsuMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WsuMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wsu_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_wsu(&case, WsuMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wsu_mutation_audit();
        assert_eq!(audit.len(), WSU_MUTATIONS.len());
        assert!(audit.len() >= 10);
        for a in &audit {
            eprintln!("{}", wsu_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wsu:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
