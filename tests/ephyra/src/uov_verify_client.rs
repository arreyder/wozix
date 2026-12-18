//! ROCK Slice 137 `wpu_pqc_uov_verify_contract` (A2-1669): pin A2-1666
//! (`4c6f5d4e`, `feat/a2-1666-wpu-uov-cli`).  Deterministic, HOST-only
//! coverage of the UOV post-quantum verification client and CLI:
//!
//! * `firmware/wpu-rp2350/wpu_uov_client.{h,c}`: the zero-heap MMIO
//!   verify helper — the parameter check order, the `o*(n*(n+1)/2+n+1)`
//!   public-key size formula with the 2048-byte staging cap, the window
//!   ID probe and the fallback rules (absent device falls back; a
//!   present device's REJECT/MALFORMED is terminal), the ops 8/9
//!   framing (`A=v`, `B=o`, START|BEGIN, feed pk/sig/digest, START|FINAL)
//!   and the R0 verdict map (1 OK / 0 REJECT / 0xFFFFFFFF MALFORMED /
//!   else TRANSPORT);
//! * `apps/maux/uovverify.c`: the CLI — `--no-offload`, `-h`/`--help`,
//!   `--digest HEX` (2*o hex digits, hex validated), the positional
//!   count rules, file-format validation (`.uovpub` header + exact
//!   sizes, signature size, the 8192-byte target cap) and the 0/1/2
//!   exit convention, with software and offload paths agreeing.
//!
//! Every mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch (`sig=uov:line*`), never by a struct
//! pin or a build error.

use crate::case::{UvCase, UvInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const UV_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const UV_CLIENT_H_SHA: &str = "f675a3a3ad3f5e1b3f7cf2b8c8ea3305e11895ffd4f84b1044e7109e5a28cf90";
pub const UV_CLIENT_C_SHA: &str = "a42cb4712c57aac86ea8d5485a0778414b0e9bfb479f4135f022513b7a8b2778";
pub const UV_VERIFY_H_SHA: &str = "001cca97d2c190177d19bc1004fb59bd77408a6ac7c0b68b9c42e05b39f1e384";
pub const UV_UOVVERIFY_SHA: &str = "13c7ecb88e542d1a426f629f14178eccb24e09ac5cf4bcddc3f52a9c99890b86";
pub const UV_HOSTTEST_SHA: &str = "26c686eac783fcdf75c86b1527e1e30278d9b2a6c0ba407686aae97dd5fd05f2";
pub const UV_DOC_SHA: &str = "3759a5254ca701b8f4942aaa0f72bbb2a99121efc6410bb5b77662f5012ed6c3";

const REL_CLIENT_H: &str = "firmware/wpu-rp2350/wpu_uov_client.h";
const REL_CLIENT_C: &str = "firmware/wpu-rp2350/wpu_uov_client.c";
const REL_VERIFY_H: &str = "firmware/wpu-rp2350/uov_verify.h";
const REL_UOVVERIFY: &str = "apps/maux/uovverify.c";
const REL_HOSTTEST: &str = "apps/maux/uovverify_host_test.c";
const REL_DOC: &str = "docs/architecture/wpu-pqc-uov.md";

fn uv_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CLIENT_C, sha: UV_CLIENT_C_SHA },
        PinFile { rel: REL_CLIENT_H, sha: UV_CLIENT_H_SHA },
        PinFile { rel: REL_VERIFY_H, sha: UV_VERIFY_H_SHA },
        PinFile { rel: REL_UOVVERIFY, sha: UV_UOVVERIFY_SHA },
        PinFile { rel: REL_HOSTTEST, sha: UV_HOSTTEST_SHA },
        PinFile { rel: REL_DOC, sha: UV_DOC_SHA },
    ]
}
fn uv_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_UV_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1666")); }
    cands.push(root);
    cands
}
pub fn uv_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&uv_candidates(), UV_REV, &uv_files())
}

// ---- status codes ---------------------------------------------------------
pub const UV_OK: i32 = 0;
pub const UV_REJECT: i32 = 1;
pub const UV_ERR_PARAM: i32 = -1;
pub const UV_ERR_TRANSPORT: i32 = -2;
pub const UV_ERR_NO_DEVICE: i32 = -3;
pub const UV_ERR_MALFORMED: i32 = -4;

#[derive(Clone, Copy)]
pub struct UvFlags {
    // wpu_uov_client.c
    pub id_probe: bool,
    pub op_begin: bool,
    pub op_final: bool,
    pub ctrl_start: bool,
    pub status_err_bit: bool,
    pub want_pk_formula: bool,
    pub staging_cap: bool,
    pub pk_len_check: bool,
    pub sig_len_check: bool,
    pub digest_len_check: bool,
    pub null_check: bool,
    pub param_bounds: bool,
    pub tp_ctx_check: bool,
    pub fallback_nodev: bool,
    pub fallback_map: bool,
    pub malformed_case: bool,
    pub transport_default: bool,
    pub feed_order: bool,
    pub feed_count: bool,
    pub wr32_order: bool,
    // apps/maux/uovverify.c
    pub no_offload_arg: bool,
    pub help_arg: bool,
    pub digest_len_fix: bool,
    pub hexval: bool,
    pub pos_count: bool,
    pub read_cap: bool,
    pub pk_size_check: bool,
    pub sig_size_check: bool,
    pub params_check: bool,
    pub digest_mode: bool,
    pub offload_force: bool,
}
impl UvFlags {
    pub fn clean() -> Self {
        Self {
            id_probe: true, op_begin: true, op_final: true, ctrl_start: true,
            status_err_bit: true, want_pk_formula: true, staging_cap: true,
            pk_len_check: true, sig_len_check: true, digest_len_check: true,
            null_check: true, param_bounds: true, tp_ctx_check: true,
            fallback_nodev: true, fallback_map: true, malformed_case: true,
            transport_default: true, feed_order: true, feed_count: true,
            wr32_order: true,
            no_offload_arg: true, help_arg: true, digest_len_fix: true, hexval: true,
            pos_count: true, read_cap: true, pk_size_check: true, sig_size_check: true,
            params_check: true, digest_mode: true, offload_force: true,
        }
    }
}

// ---- the mock device window ----------------------------------------------
#[derive(Clone, Debug, Default)]
pub struct MockWin {
    pub id: u8,
    pub regs: [u8; 16],
    pub feeds: Vec<u8>,
    pub ops: Vec<u8>,
    pub ab: Vec<u8>,
    pub err_bit: bool,
    pub verdict: u32,
    pub status_err_seen: bool,
}
impl MockWin {
    pub fn new(id: u8, err_bit: bool, verdict: u32) -> Self {
        let mut w = MockWin { id, err_bit, verdict, ..Default::default() };
        w.regs[0] = id;
        w
    }
    fn read(&self, reg: usize) -> u8 {
        if reg == 2 { return *self.ops.last().unwrap_or(&0); }
        self.regs[reg]
    }
    fn write(&mut self, reg: usize, val: u8) {
        match reg {
            2 => {
                let op = val & 0x0F;
                if val & 0x80 != 0 {
                    self.ops.push(op);
                    if op == 8 {
                        self.regs[1] = if self.err_bit { 0x01 } else { 0 };
                    } else if op == 9 {
                        self.regs[12] = self.verdict as u8;
                        self.regs[13] = (self.verdict >> 8) as u8;
                        self.regs[14] = (self.verdict >> 16) as u8;
                        self.regs[15] = (self.verdict >> 24) as u8;
                    }
                }
            }
            3 => self.feeds.push(val),
            0 | 1 => {}
            _ => self.regs[reg] = val,
        }
    }
}

/// The MMIO verify helper over a mock window, mirroring the pinned
/// client's order of checks.
fn client_verify(scen: &UvClientScen, f: &UvFlags) -> (i32, String, &'static str) {
    let n = scen.v as u32 + scen.o as u32;
    let want_pk = if f.want_pk_formula {
        scen.o as u32 * (n * (n + 1) / 2 + n + 1)
    } else {
        scen.o as u32 * (n * (n + 1) / 2 + n)
    };
    if f.null_check && (scen.null_pk || scen.null_sig || scen.null_digest) {
        return (UV_ERR_PARAM, "null".into(), "param");
    }
    if f.param_bounds && (scen.v == 0 || scen.o == 0 || scen.v > 32 || scen.o > 32) {
        return (UV_ERR_PARAM, "bounds".into(), "param");
    }
    if f.staging_cap && want_pk > 2048 {
        return (UV_ERR_PARAM, "staging".into(), "param");
    }
    if f.pk_len_check && scen.pk_len as u32 != want_pk {
        return (UV_ERR_PARAM, "pklen".into(), "param");
    }
    if f.sig_len_check && scen.sig_len as u32 != n {
        return (UV_ERR_PARAM, "siglen".into(), "param");
    }
    if f.digest_len_check && scen.digest_len as u32 != scen.o as u32 {
        return (UV_ERR_PARAM, "diglen".into(), "param");
    }
    let device = scen.tp_present && (!f.tp_ctx_check || scen.ctx_ok);
    if !device {
        return (fallback(scen, f), "fallback".into(), "sw");
    }
    let mut win = MockWin::new(scen.id_value, scen.err_bit, scen.verdict);
    if f.id_probe && win.read(0) != 0x57 {
        return (fallback(scen, f), "fallback-id".into(), "sw");
    }
    if !f.id_probe {
        // the inverted probe goes to the fallback for a present device
        return (fallback(scen, f), "fallback-inv".into(), "sw");
    }
    // A = v, B = o little-endian
    let (a, b) = (scen.v as u32, scen.o as u32);
    fn put(win: &mut MockWin, reg: usize, v: u32, f: &UvFlags) {
        let bytes = if f.wr32_order {
            [v as u8, (v >> 8) as u8, (v >> 16) as u8, (v >> 24) as u8]
        } else {
            [v as u8, (v >> 4) as u8, (v >> 16) as u8, (v >> 24) as u8]
        };
        for (i, byte) in bytes.iter().enumerate() {
            win.write(reg + i, *byte);
            win.ab.push(*byte);
        }
    }
    put(&mut win, 4, a, f);
    put(&mut win, 8, b, f);
    let ctrl = if f.ctrl_start { 0x80 } else { 0x00 };
    let begin = if f.op_begin { 8 } else { 10 };
    let final_op = if f.op_final { 9 } else { 10 };
    win.write(2, ctrl | begin);
    let err_mask = if f.status_err_bit { 0x01 } else { 0x02 };
    if win.read(1) & err_mask != 0 {
        win.status_err_seen = true;
        return (UV_ERR_PARAM, format!("err:{:x}", win.regs[1]), "offload");
    }
    let pk: Vec<u8> = (0..scen.pk_len as usize).map(|i| (i as u8).wrapping_mul(7).wrapping_add(3)).collect();
    let sig: Vec<u8> = vec![0x5a; scen.sig_len as usize];
    let dig: Vec<u8> = vec![0xa5; scen.digest_len as usize];
    let mut feeds = Vec::new();
    let mut push = |win: &mut MockWin, buf: &[u8], feeds: &mut Vec<u8>| {
        for byte in buf {
            win.write(3, *byte);
            feeds.push(*byte);
        }
    };
    let (pk_slice, sig_slice, dig_slice) = if f.feed_count {
        (&pk[..], &sig[..], &dig[..])
    } else {
        (&pk[..pk.len().saturating_sub(1)], &sig[..], &dig[..])
    };
    if f.feed_order {
        push(&mut win, pk_slice, &mut feeds);
        push(&mut win, sig_slice, &mut feeds);
        push(&mut win, dig_slice, &mut feeds);
    } else {
        push(&mut win, pk_slice, &mut feeds);
        push(&mut win, dig_slice, &mut feeds);
        push(&mut win, sig_slice, &mut feeds);
    }
    win.write(2, ctrl | final_op);
    let r = win.regs[12] as u32 | ((win.regs[13] as u32) << 8) | ((win.regs[14] as u32) << 16)
        | ((win.regs[15] as u32) << 24);
    let status = if r == 1 { UV_OK }
        else if r == 0 { UV_REJECT }
        else if f.malformed_case && r == 0xFFFF_FFFF { UV_ERR_MALFORMED }
        else if f.transport_default { UV_ERR_TRANSPORT } else { UV_ERR_MALFORMED };
    let fh: u64 = feeds.iter().fold(0xcbf29ce484222325u64, |h, &b| (h ^ b as u64).wrapping_mul(0x100000001b3));
    let ah: u64 = win.ab.iter().fold(0x84222325u64, |h, &b| (h ^ b as u64).wrapping_mul(0x100000001b3));
    let trace = format!("ops={:?} feeds={} fh={fh:08x} ah={ah:08x}", win.ops, feeds.len());
    (status, trace, "offload")
}
fn fallback(scen: &UvClientScen, f: &UvFlags) -> i32 {
    if !f.fallback_nodev && scen.fallback == 0 {
        return UV_REJECT;
    }
    match scen.fallback {
        0 => UV_ERR_NO_DEVICE,
        1 => {
            if f.fallback_map { UV_OK } else { UV_REJECT }
        }
        2 => {
            if f.fallback_map { UV_REJECT } else { UV_OK }
        }
        _ => UV_ERR_MALFORMED,
    }
}

/// One client-level scenario.
#[derive(Clone, Copy, Debug)]
pub struct UvClientScen {
    pub tp_present: bool,
    pub ctx_ok: bool,
    pub id_value: u8,
    pub err_bit: bool,
    pub verdict: u32,
    pub v: u8,
    pub o: u8,
    pub pk_len: u16,
    pub sig_len: u16,
    pub digest_len: u16,
    pub fallback: u8,
    pub null_pk: bool,
    pub null_sig: bool,
    pub null_digest: bool,
}
pub const UV_CLIENTS: [UvClientScen; 17] = [
    // 0: honest device OK
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 1,
        v: 12, o: 8, pk_len: 1848, sig_len: 20, digest_len: 8, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 1: device REJECT, terminal (fallback would say valid)
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 0,
        v: 12, o: 8, pk_len: 1848, sig_len: 20, digest_len: 8, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 2: malformed from the device
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 0xFFFF_FFFF,
        v: 12, o: 8, pk_len: 1848, sig_len: 20, digest_len: 8, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 3: implausible transport response
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 7,
        v: 12, o: 8, pk_len: 1848, sig_len: 20, digest_len: 8, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 4: absent device, fallback valid
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x00, err_bit: false, verdict: 0,
        v: 12, o: 8, pk_len: 1848, sig_len: 20, digest_len: 8, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 5: no transport at all, fallback invalid
    UvClientScen { tp_present: false, ctx_ok: false, id_value: 0x57, err_bit: false, verdict: 0,
        v: 12, o: 8, pk_len: 1848, sig_len: 20, digest_len: 8, fallback: 2, null_pk: false, null_sig: false, null_digest: false },
    // 6: device BEGIN error bit
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: true, verdict: 1,
        v: 12, o: 8, pk_len: 1848, sig_len: 20, digest_len: 8, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 7: staging cap case (v=16, o=10 -> want 3780)
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 1,
        v: 16, o: 10, pk_len: 3780, sig_len: 26, digest_len: 10, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 8: sigma-table shape (v=2, o=2 -> want 2*(4*5/2+4+1)=2*15=30)
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 1,
        v: 2, o: 2, pk_len: 30, sig_len: 4, digest_len: 2, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 9: pk too long
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 1,
        v: 12, o: 8, pk_len: 1849, sig_len: 20, digest_len: 8, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 10: v = 0 bounds (sizes match what the mutated skip would accept)
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 1,
        v: 0, o: 8, pk_len: 360, sig_len: 8, digest_len: 8, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 11: no device and no fallback
    UvClientScen { tp_present: false, ctx_ok: false, id_value: 0x57, err_bit: false, verdict: 0,
        v: 12, o: 8, pk_len: 1848, sig_len: 20, digest_len: 8, fallback: 0, null_pk: false, null_sig: false, null_digest: false },
    // 12: signature length mismatch (mutated skip would proceed)
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 1,
        v: 12, o: 8, pk_len: 1848, sig_len: 21, digest_len: 8, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 13: digest length mismatch
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 1,
        v: 12, o: 8, pk_len: 1848, sig_len: 20, digest_len: 9, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 14: NULL pk pointer
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 1,
        v: 12, o: 8, pk_len: 1848, sig_len: 20, digest_len: 8, fallback: 1, null_pk: true, null_sig: false, null_digest: false },
    // 15: transport ctx NULL
    UvClientScen { tp_present: true, ctx_ok: false, id_value: 0x57, err_bit: false, verdict: 0,
        v: 12, o: 8, pk_len: 1848, sig_len: 20, digest_len: 8, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
    // 16: v >= 16 with sizes inside the staging cap (A-lane byte 1 nonzero)
    UvClientScen { tp_present: true, ctx_ok: true, id_value: 0x57, err_bit: false, verdict: 1,
        v: 16, o: 2, pk_len: 380, sig_len: 18, digest_len: 2, fallback: 1, null_pk: false, null_sig: false, null_digest: false },
];

// ---- the CLI model --------------------------------------------------------
/// One CLI scenario over a tiny mock fs (see `uv_cli_bytes`).
#[derive(Clone, Copy, Debug)]
pub struct UvCliScen {
    pub name: &'static str,
    pub args: &'static [&'static str],
    pub pub_bytes: i32,      // -1 = missing file
    pub sig_bytes: i32,
    pub msg_bytes: i32,      // -1 = missing file, -2 = digest mode
    pub sig_good: bool,
    pub digest_mode: bool,
    pub digest_hex: &'static str, // empty = derive the good digest
    pub device: bool,        // a transport is supplied
    pub no_offload: bool,    // scenario passes --no-offload (from args)
}
pub const UV_CLIS: [UvCliScen; 19] = [
    UvCliScen { name: "valid-offload", args: &["uovverify", "pub", "sig", "msg"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: 40, sig_good: true, digest_mode: false, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "no-offload", args: &["uovverify", "--no-offload", "pub", "sig", "msg"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: 40, sig_good: true, digest_mode: false, digest_hex: "", device: true, no_offload: true },
    UvCliScen { name: "sw-null", args: &["uovverify", "pub", "sig", "msg"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: 40, sig_good: true, digest_mode: false, digest_hex: "", device: false, no_offload: false },
    UvCliScen { name: "digest-good", args: &["uovverify", "pub", "sig", "--digest", "hex"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: -2, sig_good: true, digest_mode: true, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "digest-wrong", args: &["uovverify", "pub", "sig", "--digest", "hexbad"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: -2, sig_good: true, digest_mode: true, digest_hex: "bad", device: true, no_offload: false },
    UvCliScen { name: "digest-short", args: &["uovverify", "pub", "sig", "--digest", "abc"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: -2, sig_good: true, digest_mode: true, digest_hex: "abc", device: true, no_offload: false },
    UvCliScen { name: "digest-nonhex", args: &["uovverify", "pub", "sig", "--digest", "zz00112233445566"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: -2, sig_good: true, digest_mode: true, digest_hex: "zz00112233445566", device: true, no_offload: false },
    UvCliScen { name: "tampered-msg", args: &["uovverify", "pub", "sig", "msg"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: 40, sig_good: false, digest_mode: false, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "tampered-sig", args: &["uovverify", "pub", "sig", "msg"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: 40, sig_good: false, digest_mode: false, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "truncated-pub", args: &["uovverify", "pub", "sig", "msg"], pub_bytes: 1000, sig_bytes: 20, msg_bytes: 40, sig_good: true, digest_mode: false, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "help", args: &["uovverify", "--help"], pub_bytes: -1, sig_bytes: -1, msg_bytes: -1, sig_good: true, digest_mode: false, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "missing-args", args: &["uovverify", "pub"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: 40, sig_good: true, digest_mode: false, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "missing-pub", args: &["uovverify", "pub", "sig", "msg"], pub_bytes: -1, sig_bytes: 20, msg_bytes: 40, sig_good: true, digest_mode: false, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "unknown-opt", args: &["uovverify", "--bogus", "pub", "sig", "msg"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: 40, sig_good: true, digest_mode: false, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "bad-params", args: &["uovverify", "pub", "sig", "msg"], pub_bytes: 30, sig_bytes: 8, msg_bytes: 40, sig_good: true, digest_mode: false, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "bad-sig-size", args: &["uovverify", "pub", "sig", "msg"], pub_bytes: 1850, sig_bytes: 19, msg_bytes: 40, sig_good: true, digest_mode: false, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "digest-pos3", args: &["uovverify", "pub", "sig", "--digest", "hex", "msg"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: 40, sig_good: true, digest_mode: true, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "pub-too-long", args: &["uovverify", "pub", "sig", "msg"], pub_bytes: 1860, sig_bytes: 20, msg_bytes: 40, sig_good: true, digest_mode: false, digest_hex: "", device: true, no_offload: false },
    UvCliScen { name: "msg-over-cap", args: &["uovverify", "pub", "sig", "msg"], pub_bytes: 1850, sig_bytes: 20, msg_bytes: 9000, sig_good: true, digest_mode: false, digest_hex: "", device: true, no_offload: false },
];

fn uov_pk_len(v: u32, o: u32) -> u32 {
    let n = v + o;
    o * (n * (n + 1) / 2 + n + 1)
}
/// The client's deterministic stand-in for SHA-256(msg)[0..m).
fn uv_digest(msg: &[u8], m: usize) -> Vec<u8> {
    let mut h: u64 = 0xcbf29ce484222325;
    for &b in msg { h = (h ^ b as u64).wrapping_mul(0x100000001b3); }
    (0..m).map(|i| ((h >> ((i % 8) * 8)) as u8) ^ (i as u8).wrapping_mul(0x1d)).collect()
}
fn run_cli(scen: &UvCliScen, f: &UvFlags, cli_only: bool) -> (i32, &'static str) {
    // argument scan
    let mut npos = 0usize;
    let mut use_digest = false;
    let mut no_offload = false;
    let mut i = 1usize;
    while i < scen.args.len() {
        let a = scen.args[i];
        if a == "--no-offload" && f.no_offload_arg {
            no_offload = true;
        } else if (a == "-h" || a == "--help") && f.help_arg {
            return (0, "help");
        } else if a == "--digest" {
            if use_digest || i + 1 >= scen.args.len() { return (2, "usage"); }
            use_digest = true;
            i += 1;
        } else if a.starts_with('-') && a.len() > 1 {
            return (2, "usage");
        } else {
            if npos >= 3 { return (2, "usage"); }
            npos += 1;
        }
        i += 1;
    }
    if f.pos_count {
        if (use_digest && npos != 2) || (!use_digest && npos != 3) { return (2, "usage"); }
    } else if npos != 3 {
        return (2, "usage");
    }
    // file reads
    let (v, o) = (12u32, 8u32);
    let want_pk = if f.params_check { uov_pk_len(v, o) } else { uov_pk_len(v, o).saturating_sub(16) };
    let pub_len = if scen.pub_bytes < 0 { return (2, "io"); } else { scen.pub_bytes as u32 };
    if pub_len < 2 { return (2, "fmt"); }
    if f.pk_size_check && pub_len != want_pk + 2 { return (2, "fmt"); }
    let sig_len = if scen.sig_bytes < 0 { return (2, "io"); } else { scen.sig_bytes as u32 };
    if f.sig_size_check && sig_len != v + o { return (2, "fmt"); }
    // digest
    let good = scen.sig_good;
    let (verdict_ok, mode);
    if cli_only {
        return (if good { 0 } else { 1 }, "sw");
    }
    if scen.digest_mode && f.digest_mode {
        let hex = if scen.digest_hex.is_empty() {
            let d = uv_digest(b"msg", o as usize);
            d.iter().map(|b| format!("{b:02x}")).collect::<String>()
        } else if scen.digest_hex == "bad" {
            let mut d = uv_digest(b"msg", o as usize);
            d[0] ^= 0xff;
            d.iter().map(|b| format!("{b:02x}")).collect::<String>()
        } else {
            scen.digest_hex.to_string()
        };
        let want = if f.digest_len_fix { 2 * o as usize } else { o as usize };
        if hex.len() != want { return (2, "usage"); }
        let mut parsed = Vec::new();
        for pair in hex.as_bytes().chunks(2) {
            if pair.len() != 2 { return (2, "usage"); }
            let hv = |c: u8| -> Option<u8> {
                match c {
                    b'0'..=b'9' => Some(c - b'0'),
                    b'a'..=b'f' => Some(c - b'a' + if f.hexval { 10 } else { 11 }),
                    b'A'..=b'F' => Some(c - b'A' + if f.hexval { 10 } else { 11 }),
                    _ => None,
                }
            };
            match (hv(pair[0]), hv(pair[1])) {
                (Some(hi), Some(lo)) => parsed.push((hi << 4) | lo),
                _ => return (2, "usage"),
            }
        }
        let good_digest = uv_digest(b"msg", o as usize);
        let digest_ok = parsed == good_digest;
        let ok = good && digest_ok;
        mode = if no_offload { "sw" } else if scen.device { "offload" } else { "sw" };
        verdict_ok = ok;
    } else {
        let msg_len = if scen.msg_bytes < 0 { return (2, "io"); } else { scen.msg_bytes as u32 };
        if f.read_cap && msg_len > 8192 { return (2, "io"); }
        let _ = uv_digest(&vec![0u8; msg_len as usize], o as usize);
        mode = if no_offload { "sw" } else if scen.device { "offload" } else { "sw" };
        verdict_ok = good;
    }
    let _ = (v, o, want_pk, sig_len);
    (if verdict_ok { 0 } else { 1 }, mode)
}

// ---- case model -----------------------------------------------------------
pub fn uv_client_scen(idx: usize) -> UvClientScen { UV_CLIENTS[idx % UV_CLIENTS.len()] }
pub fn uv_cli_scen(idx: usize) -> UvCliScen { UV_CLIS[idx % UV_CLIS.len()] }

fn model_line(f: &UvFlags, mask: &[u32; 2], inp: &UvInput) -> String {
    match inp.kind {
        0 => {
            let scen = uv_client_scen(inp.p0 as usize);
            let (st, trace, mode) = client_verify(&scen, f);
            format!("0 {st} mode={mode} {trace}")
        }
        1 => {
            let scen = uv_cli_scen(inp.p0 as usize);
            let (rc, mode) = run_cli(&scen, f, false);
            format!("1 {rc} mode={mode}")
        }
        _ => format!("2 {}", mask[inp.p0 as usize]),
    }
}
fn full_masks() -> [u32; 2] { [0x3, 0x1] }
fn expected_line(inp: &UvInput) -> String {
    model_line(&UvFlags::clean(), &full_masks(), inp)
}

// ---- mutations ------------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UvMut {
    Clean,
    IdDropped, OpBeginDropped, OpFinalDropped, CtrlStartDropped, StatusErrDropped,
    WantPkFormulaDropped, StagingCapDropped, PkLenDropped, SigLenDropped,
    DigestLenDropped, NullArgDropped, VBoundsDropped, TpCtxDropped,
    FallbackNoDeviceDropped, FallbackMapDropped, MalformedDropped,
    TransportDefaultDropped, FeedOrderDropped, FeedCountDropped, Wr32OrderDropped,
    NoOffloadDropped, HelpDropped, DigestLenDropped2, HexValDropped, PosCountDropped,
    ReadCapDropped, PkSizeDropped, SigSizeDropped, DigestModeDropped, OffloadForceDropped,
}
pub const UV_MUTATIONS: [UvMut; 30] = [
    UvMut::IdDropped, UvMut::OpBeginDropped, UvMut::OpFinalDropped, UvMut::CtrlStartDropped,
    UvMut::StatusErrDropped, UvMut::WantPkFormulaDropped, UvMut::StagingCapDropped,
    UvMut::PkLenDropped, UvMut::SigLenDropped, UvMut::DigestLenDropped, UvMut::NullArgDropped,
    UvMut::VBoundsDropped, UvMut::TpCtxDropped, UvMut::FallbackNoDeviceDropped,
    UvMut::FallbackMapDropped, UvMut::MalformedDropped, UvMut::TransportDefaultDropped,
    UvMut::FeedOrderDropped, UvMut::FeedCountDropped, UvMut::Wr32OrderDropped,
    UvMut::NoOffloadDropped, UvMut::HelpDropped, UvMut::DigestLenDropped2, UvMut::HexValDropped,
    UvMut::PosCountDropped, UvMut::ReadCapDropped, UvMut::PkSizeDropped, UvMut::SigSizeDropped,
    UvMut::DigestModeDropped, UvMut::OffloadForceDropped,
];
impl UvMut {
    pub fn tag(self) -> &'static str {
        match self {
            UvMut::Clean => "clean",
            UvMut::IdDropped => "IdDropped", UvMut::OpBeginDropped => "OpBeginDropped",
            UvMut::OpFinalDropped => "OpFinalDropped", UvMut::CtrlStartDropped => "CtrlStartDropped",
            UvMut::StatusErrDropped => "StatusErrDropped", UvMut::WantPkFormulaDropped => "WantPkFormulaDropped",
            UvMut::StagingCapDropped => "StagingCapDropped", UvMut::PkLenDropped => "PkLenDropped",
            UvMut::SigLenDropped => "SigLenDropped", UvMut::DigestLenDropped => "DigestLenDropped",
            UvMut::NullArgDropped => "NullArgDropped", UvMut::VBoundsDropped => "VBoundsDropped",
            UvMut::TpCtxDropped => "TpCtxDropped", UvMut::FallbackNoDeviceDropped => "FallbackNoDeviceDropped",
            UvMut::FallbackMapDropped => "FallbackMapDropped", UvMut::MalformedDropped => "MalformedDropped",
            UvMut::TransportDefaultDropped => "TransportDefaultDropped", UvMut::FeedOrderDropped => "FeedOrderDropped",
            UvMut::FeedCountDropped => "FeedCountDropped", UvMut::Wr32OrderDropped => "Wr32OrderDropped",
            UvMut::NoOffloadDropped => "NoOffloadDropped", UvMut::HelpDropped => "HelpDropped",
            UvMut::DigestLenDropped2 => "DigestLenDropped2", UvMut::HexValDropped => "HexValDropped",
            UvMut::PosCountDropped => "PosCountDropped", UvMut::ReadCapDropped => "ReadCapDropped",
            UvMut::PkSizeDropped => "PkSizeDropped", UvMut::SigSizeDropped => "SigSizeDropped",
            UvMut::DigestModeDropped => "DigestModeDropped", UvMut::OffloadForceDropped => "OffloadForceDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            UvMut::Clean => "clean",
            UvMut::IdDropped | UvMut::OpBeginDropped | UvMut::OpFinalDropped | UvMut::CtrlStartDropped
            | UvMut::StatusErrDropped | UvMut::WantPkFormulaDropped | UvMut::StagingCapDropped
            | UvMut::PkLenDropped | UvMut::SigLenDropped | UvMut::DigestLenDropped
            | UvMut::NullArgDropped | UvMut::VBoundsDropped | UvMut::TpCtxDropped
            | UvMut::FallbackNoDeviceDropped | UvMut::FallbackMapDropped | UvMut::MalformedDropped
            | UvMut::TransportDefaultDropped | UvMut::FeedOrderDropped | UvMut::FeedCountDropped
            | UvMut::Wr32OrderDropped => "client",
            UvMut::NoOffloadDropped | UvMut::HelpDropped | UvMut::DigestLenDropped2
            | UvMut::HexValDropped | UvMut::PosCountDropped | UvMut::ReadCapDropped
            | UvMut::PkSizeDropped | UvMut::SigSizeDropped | UvMut::DigestModeDropped
            | UvMut::OffloadForceDropped => "cli",
        }
    }
    fn index(self) -> usize {
        if self == UvMut::Clean { return 0; }
        UV_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

pub fn mutated(mode: UvMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (UvMut::Clean, _) => Ok(src.to_string()),
        (UvMut::IdDropped, REL_CLIENT_C) => one(src,
            "    if (tp->read(tp->ctx, REG_ID) != WPU_UOV_CLIENT_ID)",
            "    if (tp->read(tp->ctx, REG_ID) == WPU_UOV_CLIENT_ID)"),
        (UvMut::OpBeginDropped, REL_CLIENT_C) => one(src, "#define OP_BEGIN   8u", "#define OP_BEGIN   10u"),
        (UvMut::OpFinalDropped, REL_CLIENT_C) => one(src, "#define OP_FINAL   9u", "#define OP_FINAL   10u"),
        (UvMut::CtrlStartDropped, REL_CLIENT_C) => one(src, "#define CTRL_START 0x80u", "#define CTRL_START 0x00u"),
        (UvMut::StatusErrDropped, REL_CLIENT_C) => one(src, "#define STATUS_ERR 0x01u", "#define STATUS_ERR 0x02u"),
        (UvMut::WantPkFormulaDropped, REL_CLIENT_C) => one(src,
            "    want_pk = (uint32_t)o * (n * (n + 1) / 2 + n + 1);",
            "    want_pk = (uint32_t)o * (n * (n + 1) / 2 + n);"),
        (UvMut::StagingCapDropped, REL_CLIENT_C) => one(src,
            "    if (want_pk > WPU_UOV_STAGING_MAX_PK) return WPU_UOV_ERR_PARAM;",
            "    if (want_pk > 4096u) return WPU_UOV_ERR_PARAM;"),
        (UvMut::PkLenDropped, REL_CLIENT_C) => one(src,
            "    if (pk_len != (uint16_t)want_pk || sig_len != (uint16_t)n ||",
            "    if (pk_len < (uint16_t)want_pk || sig_len != (uint16_t)n ||"),
        (UvMut::SigLenDropped, REL_CLIENT_C) => one(src,
            "    if (pk_len != (uint16_t)want_pk || sig_len != (uint16_t)n ||",
            "    if (pk_len != (uint16_t)want_pk || 0 ||"),
        (UvMut::DigestLenDropped, REL_CLIENT_C) => one(src,
            "        digest_len != (uint16_t)o) return WPU_UOV_ERR_PARAM;",
            "        0) return WPU_UOV_ERR_PARAM;"),
        (UvMut::NullArgDropped, REL_CLIENT_C) => one(src,
            "    if (!pk || !sig || !digest) return WPU_UOV_ERR_PARAM;",
            "    if (!sig || !digest) return WPU_UOV_ERR_PARAM;"),
        (UvMut::VBoundsDropped, REL_CLIENT_C) => one(src,
            "    if (v == 0 || o == 0 || v > 32 || o > 32) return WPU_UOV_ERR_PARAM;",
            "    if (o == 0 || v > 32 || o > 32) return WPU_UOV_ERR_PARAM;"),
        (UvMut::TpCtxDropped, REL_CLIENT_C) => one(src,
            "    if (!tp || !tp->read || !tp->write || !tp->ctx)",
            "    if (!tp || !tp->read || !tp->write)"),
        (UvMut::FallbackNoDeviceDropped, REL_CLIENT_C) => one(src,
            "    if (!fb) return WPU_UOV_ERR_NO_DEVICE;",
            "    if (!fb) return WPU_UOV_REJECT;"),
        (UvMut::FallbackMapDropped, REL_CLIENT_C) => one(src,
            "    return r == 1 ? WPU_UOV_OK : r == 0 ? WPU_UOV_REJECT : WPU_UOV_ERR_MALFORMED;",
            "    return r == 1 ? WPU_UOV_REJECT : r == 0 ? WPU_UOV_OK : WPU_UOV_ERR_MALFORMED;"),
        (UvMut::MalformedDropped, REL_CLIENT_C) => one(src,
            "      if (r == 0xFFFFFFFFu) return WPU_UOV_ERR_MALFORMED;",
            "      if (r == 0xFFFFFFFEu) return WPU_UOV_ERR_MALFORMED;"),
        (UvMut::TransportDefaultDropped, REL_CLIENT_C) => one(src,
            "      return WPU_UOV_ERR_TRANSPORT; }",
            "      return WPU_UOV_ERR_MALFORMED; }"),
        (UvMut::FeedOrderDropped, REL_CLIENT_C) => one(src,
            "    for (i = 0; i < sig_len; ++i) tp->write(tp->ctx, REG_FEED, sig[i]);\n    for (i = 0; i < digest_len; ++i) tp->write(tp->ctx, REG_FEED, digest[i]);",
            "    for (i = 0; i < digest_len; ++i) tp->write(tp->ctx, REG_FEED, digest[i]);\n    for (i = 0; i < sig_len; ++i) tp->write(tp->ctx, REG_FEED, sig[i]);"),
        (UvMut::FeedCountDropped, REL_CLIENT_C) => one(src,
            "    for (i = 0; i < pk_len; ++i) tp->write(tp->ctx, REG_FEED, pk[i]);",
            "    for (i = 0; i < pk_len - 1u; ++i) tp->write(tp->ctx, REG_FEED, pk[i]);"),
        (UvMut::Wr32OrderDropped, REL_CLIENT_C) => one(src,
            "    tp->write(tp->ctx, (uint8_t)(reg + 1), (uint8_t)(v >> 8));",
            "    tp->write(tp->ctx, (uint8_t)(reg + 1), (uint8_t)(v >> 4));"),
        (UvMut::NoOffloadDropped, REL_UOVVERIFY) => one(src,
            "        if (!strcmp(argv[i], \"--no-offload\")) {\n            no_offload = 1;",
            "        if (0) {\n            no_offload = 1;"),
        (UvMut::HelpDropped, REL_UOVVERIFY) => one(src,
            "        } else if (!strcmp(argv[i], \"-h\") || !strcmp(argv[i], \"--help\")) {",
            "        } else if (0) {"),
        (UvMut::DigestLenDropped2, REL_UOVVERIFY) => one(src,
            "        if (strlen(digest_hex) != 2u * p.o) {",
            "        if (strlen(digest_hex) != 2u * p.o + 1u) {"),
        (UvMut::HexValDropped, REL_UOVVERIFY) => one(src,
            "    if (c >= 'a' && c <= 'f') return c - 'a' + 10;",
            "    if (c >= 'a' && c <= 'f') return c - 'a' + 11;"),
        (UvMut::PosCountDropped, REL_UOVVERIFY) => one(src,
            "    if (use_digest ? npos != 2 : npos != 3) { usage(stderr); return 2; }",
            "    if (npos != 3) { usage(stderr); return 2; }"),
        (UvMut::ReadCapDropped, REL_UOVVERIFY) => one(src,
            "        if (got == cap) {\n            int c = fgetc(f);\n            fclose(f);\n            return c == EOF ? (int)got : -2;\n        }",
            "        if (0) {\n            int c = fgetc(f);\n            fclose(f);\n            return c == EOF ? (int)got : -2;\n        }"),
        (UvMut::PkSizeDropped, REL_UOVVERIFY) => one(src,
            "    if ((unsigned)got != pk_len + 2) {",
            "    if ((unsigned)got < pk_len + 2) {"),
        (UvMut::SigSizeDropped, REL_UOVVERIFY) => one(src,
            "    if ((unsigned)got != (unsigned)p.v + p.o) {",
            "    if ((unsigned)got < (unsigned)p.v + p.o) {"),
        (UvMut::DigestModeDropped, REL_UOVVERIFY) => one(src,
            "    if (use_digest) {\n        unsigned k;",
            "    if (0) {\n        unsigned k;"),
        (UvMut::OffloadForceDropped, REL_UOVVERIFY) => one(src,
            "    st = wpu_uov_mmio_verify(no_offload ? (const wpu_uov_transport_t *)0 : tp,",
            "    st = wpu_uov_mmio_verify(tp,"),
        _ => Ok(src.to_string()),
    }
}

// ---- build ----------------------------------------------------------------
struct UvBuild { f: UvFlags, mask: [u32; 2] }

fn flag_of(v: bool, bit: u32) -> u32 { if v { bit } else { 0 } }

fn build_at(tree: &Path, mode: UvMut) -> Result<UvBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let cc = src(REL_CLIENT_C)?;
    let uv = src(REL_UOVVERIFY)?;
    let _ = src(REL_CLIENT_H)?;
    let _ = src(REL_VERIFY_H)?;
    let _ = src(REL_HOSTTEST)?;
    let _ = src(REL_DOC)?;
    let f = UvFlags {
        id_probe: cc.contains("if (tp->read(tp->ctx, REG_ID) != WPU_UOV_CLIENT_ID)"),
        op_begin: cc.contains("#define OP_BEGIN   8u"),
        op_final: cc.contains("#define OP_FINAL   9u"),
        ctrl_start: cc.contains("#define CTRL_START 0x80u"),
        status_err_bit: cc.contains("#define STATUS_ERR 0x01u"),
        want_pk_formula: cc.contains("(n * (n + 1) / 2 + n + 1)"),
        staging_cap: cc.contains("want_pk > WPU_UOV_STAGING_MAX_PK"),
        pk_len_check: cc.contains("if (pk_len != (uint16_t)want_pk || sig_len != (uint16_t)n ||"),
        sig_len_check: cc.contains("sig_len != (uint16_t)n ||"),
        digest_len_check: cc.contains("digest_len != (uint16_t)o) return WPU_UOV_ERR_PARAM;"),
        null_check: cc.contains("if (!pk || !sig || !digest) return WPU_UOV_ERR_PARAM;"),
        param_bounds: cc.contains("if (v == 0 || o == 0 || v > 32 || o > 32)"),
        tp_ctx_check: cc.contains("if (!tp || !tp->read || !tp->write || !tp->ctx)"),
        fallback_nodev: cc.contains("if (!fb) return WPU_UOV_ERR_NO_DEVICE;"),
        fallback_map: cc.contains("return r == 1 ? WPU_UOV_OK : r == 0 ? WPU_UOV_REJECT : WPU_UOV_ERR_MALFORMED;"),
        malformed_case: cc.contains("if (r == 0xFFFFFFFFu) return WPU_UOV_ERR_MALFORMED;"),
        transport_default: cc.contains("return WPU_UOV_ERR_TRANSPORT; }"),
        feed_order: cc.contains("for (i = 0; i < sig_len; ++i) tp->write(tp->ctx, REG_FEED, sig[i]);\n    for (i = 0; i < digest_len; ++i)"),
        feed_count: cc.contains("for (i = 0; i < pk_len; ++i)"),
        wr32_order: cc.contains("tp->write(tp->ctx, (uint8_t)(reg + 1), (uint8_t)(v >> 8));"),
        no_offload_arg: uv.contains("if (!strcmp(argv[i], \"--no-offload\"))"),
        help_arg: uv.contains("else if (!strcmp(argv[i], \"-h\") || !strcmp(argv[i], \"--help\"))"),
        digest_len_fix: uv.contains("strlen(digest_hex) != 2u * p.o)"),
        hexval: uv.contains("if (c >= 'a' && c <= 'f') return c - 'a' + 10;"),
        pos_count: uv.contains("if (use_digest ? npos != 2 : npos != 3)"),
        read_cap: uv.contains("if (got == cap) {"),
        pk_size_check: uv.contains("if ((unsigned)got != pk_len + 2) {"),
        sig_size_check: uv.contains("if ((unsigned)got != (unsigned)p.v + p.o) {"),
        params_check: uv.contains("!uov_params_valid(&p) || uov_pk_len(&p) > 2048"),
        digest_mode: uv.contains("if (use_digest) {\n        unsigned k;"),
        offload_force: uv.contains("no_offload ? (const wpu_uov_transport_t *)0 : tp"),
    };
    let mask = [
        flag_of(f.no_offload_arg, 1) | flag_of(f.help_arg, 2),
        flag_of(f.offload_force, 1),
    ];
    Ok(UvBuild { f, mask })
}
fn build(mode: UvMut) -> Result<UvBuild, String> { build_at(&uv_tree()?, mode) }
fn build_for_uv(mode: UvMut) -> Result<&'static UvBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<UvBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=UV_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match uv_tree() {
        Ok(t) => uv_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn uv_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("wpu_uov_client.h sha", crate::sha256::sha256_hex(&rd(REL_CLIENT_H)) == UV_CLIENT_H_SHA),
        ("wpu_uov_client.c sha", crate::sha256::sha256_hex(&rd(REL_CLIENT_C)) == UV_CLIENT_C_SHA),
        ("uov_verify.h sha", crate::sha256::sha256_hex(&rd(REL_VERIFY_H)) == UV_VERIFY_H_SHA),
        ("uovverify.c sha", crate::sha256::sha256_hex(&rd(REL_UOVVERIFY)) == UV_UOVVERIFY_SHA),
        ("uovverify_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOSTTEST)) == UV_HOSTTEST_SHA),
        ("wpu-pqc-uov.md sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == UV_DOC_SHA),
    ];
    match build_at(tree, UvMut::Clean) {
        Ok(_) => v.push(("build", true)),
        Err(e) => v.push(("build", e.is_empty())),
    }
    v
}

// ---- run ------------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct UvRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

pub fn run_uv(case: &UvCase, mode: UvMut) -> Result<UvRun, String> {
    if !pins_ok() { return Err("wpu_pqc_uov_verify_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_pqc_uov_verify_contract: case out of support".into()); }
    let build = build_for_uv(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, &build.mask, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("uov:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(UvRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_uv_clean(case: &UvCase, _mutate: bool) -> Result<UvRun, String> { run_uv(case, UvMut::Clean) }
pub fn uv_witness_case() -> UvCase { UvCase { inputs: crate::case::uv_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct UvMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn uv_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn uv_audit_line(a: &UvMutantAudit) -> String {
    format!("uov: mutation {} killed={} sig={}", a.mutant, a.killed, uv_sig_kind(&a.killed_by))
}
pub fn uv_mutation_audit() -> Vec<UvMutantAudit> {
    static A: OnceLock<Vec<UvMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = uv_witness_case();
        UV_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_uv(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            UvMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[UvMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = uv_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_uv(&case, UvMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = uv_mutation_audit();
        assert_eq!(audit.len(), UV_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", uv_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("uov:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 2, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = UvCase { inputs: vec![
            UvInput { kind: 0, p0: 1, p1: 0, p2: 0 },
            UvInput { kind: 2, p0: 0, p1: 0, p2: 0 },
        ]};
        let cands = crate::case::uv_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = uv_witness_case();
        for cand in crate::case::uv_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
