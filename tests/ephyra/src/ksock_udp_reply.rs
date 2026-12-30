//! ROCK-59 `ksock_udp_reply` (A2-1323): pin the a2-1321 (`645ef55a`)
//! `sdk/maux/common/ksock.c`, `net_udp.c` and `net_reply_host_test.c`
//! contracts (with the A2-1296 `w5100.drv` UDP framing rules they
//! document) HOST-side.
//!
//! * **`ksock.c` descriptor marshalling**: `ksock_open`/`ksock_listen`
//!   build the 8-byte block (local port hi/lo, peer IPv4, peer port
//!   hi/lo) and pass `NETOP_SOCK`/`NETOP_LISTEN` through `SYS_NET`
//!   operation 28 with the block's address; a status-bit result
//!   (`0x100`) fails through `maux_fail`, never as a descriptor;
//!   `ksock_status` uses `NETOP_SSTAT`; `ksock_accept` retries only on
//!   `EAGAIN` while the descriptor is not `O_NONBLOCK`.
//! * **`net_udp.c` gateway framing**: one datagram is one `U` frame
//!   bounded by `UDP_MAX_PAYLOAD` (192, == the gateway's MaxPayload),
//!   `host:port\0payload`, an empty/oversized hostport is refused
//!   (`EINVAL`/`ENAMETOOLONG`), payload overflow is `EINVAL` with
//!   nothing sent, and only status `ST_OK` (1) succeeds.
//! * **`w5100.drv` UDP rules** (A2-1296, transcribed from the pinned
//!   `os/maux/direct/drv/w5100.s`): `SK_CAP` 512 is the TCP bytes one
//!   call moves, `SK_UDP_CAP` 2048 is the whole-datagram UDP cap; a UDP
//!   write past the cap is `EINVAL` whole (never truncated), a write
//!   waits (`EAGAIN`) when the ring cannot take it, a UDP read is
//!   `min(caller, cap, datagram)` with the rest dropped, and it points
//!   the socket destination at the datagram's sender so the reply goes
//!   back to the source port (older 255-byte drivers reply only to the
//!   open peer; `spflash`'s 128-byte chunked mode covers them).
//! * **`net_reply_host_test.c` reply offsets**: `rtt = reply[0] |
//!   reply[1]<<8` while `reply[2..5]` carries the IPv4 (the pre-A2-678
//!   off-by-one read `reply[1]` as the first digit); a <2-byte reply
//!   leaves RTT untouched, a <6-byte reply reports no IPv4, and a
//!   non-success status fails without touching the outputs.
//!
//! The harness host-compiles the pinned C unchanged (textually
//! included) and carries the `w5100.s` / reply transcription; the
//! reference model below predicts every record. Mutations patch the
//! production C or the transcription and recompile: each must lose.

use crate::case::{KurCase, KurInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

const KUR_KSOCK_C_REL: &str = "sdk/maux/common/ksock.c";
const KUR_NET_UDP_C_REL: &str = "sdk/maux/common/net_udp.c";
const KUR_REPLY_TEST_REL: &str = "sdk/maux/common/net_reply_host_test.c";
const KUR_KSOCK_H_REL: &str = "sdk/maux/include/ksock.h";
const KUR_W5100_REL: &str = "os/maux/direct/drv/w5100.s";

/// Pinned a2-1321 @ `645ef55a` bytes (the fold revision this slice pins).
const KUR_KSOCK_C_SHA: &str = "8a1c1a6be202ce46425406be79596c885a25daf299951419ac99df44a1e19687";
const KUR_NET_UDP_C_SHA: &str = "8f4efd2b13f3848f4cb7c61cbed385e7252357c22d36a8e0122cbac9fa744e1d";
const KUR_REPLY_TEST_SHA: &str = "b2b5eb6b4e035a75f4cf9ed46cadbfe12260fd489a1365bd2391dfeb54065a1d";
const KUR_KSOCK_H_SHA: &str = "5731c938f11ca6511599dad245bdff40b9459b44070dd239771c01aa5511d883";
const KUR_W5100_SHA: &str = "3f75353c987f97141dd573eef77428a98730903f59373e15ae4329bad9ce95f1";

/// Resolve the pinned tree (`$A2_KUR_TREE`, sibling `a2-1321`, then this
/// repo once the A2-1296/A2-1312 revisions have merged into it).
pub const KUR_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";

fn kur_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: KUR_KSOCK_C_REL, sha: KUR_KSOCK_C_SHA },
        PinFile { rel: KUR_NET_UDP_C_REL, sha: KUR_NET_UDP_C_SHA },
        PinFile { rel: KUR_REPLY_TEST_REL, sha: KUR_REPLY_TEST_SHA },
        PinFile { rel: KUR_KSOCK_H_REL, sha: KUR_KSOCK_H_SHA },
        PinFile { rel: KUR_W5100_REL, sha: KUR_W5100_SHA },
        // Compile inputs the driver reads from the tree (forced-mode completeness).
        PinFile { rel: "sdk/maux/common/osmaperrno.c", sha: "da28e91013c7190c5ea34dde13886b03bb72db5bfd704c21dec9792f528ecdad" },
        PinFile { rel: "sdk/maux/common/internal.h", sha: "a35a48dc1c100ffe7be670ec2f382cb2ab023cce305920d03cbe707b25108f0c" },
        PinFile { rel: "sdk/maux/include/net.h", sha: "1241741a27e9e356628c33d776ff643f4187921bcf65eaa79add1cdc3117aa90" },
        PinFile { rel: "sdk/maux/common/net_window.h", sha: "70242f6b568d70a2fd1a1e784bd50707cc289e35cac63f05ee6b274d8a3c2402" },
        PinFile { rel: "sdk/maux/include/maux.h", sha: "76cc1ca0193c013f13d537ea7694ea8a2910811f930cf83c32811a0b3bc09c80" },
        PinFile { rel: "sdk/maux/include/errno.h", sha: "e5c09d08ebca8762e22adb16a252a34da9390cf71ec2304015dd7a3da41ceca4" },
        PinFile { rel: "sdk/maux/include/limits.h", sha: "7579e1e922e89dc7d427754d8787b06d73af1ef578e32053fa5f5482789c3da9" },
        PinFile { rel: "sdk/maux/include/poll.h", sha: "44bcd7f94e0e284f8e597005190b6961fb1a2ab8b835bba857388599a6a5a561" },
    ]
}

pub fn kur_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_KUR_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1321"));
    }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, KUR_REV, &kur_files())
}

/// Fail-closed source pins: every file byte and contract marker the slice
/// claims to pin must still be present.
pub fn kur_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let read = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let ksock = read(KUR_KSOCK_C_REL);
    let udp = read(KUR_NET_UDP_C_REL);
    let reply = read(KUR_REPLY_TEST_REL);
    let kh = read(KUR_KSOCK_H_REL);
    let w5 = read(KUR_W5100_REL);
    let ks = String::from_utf8_lossy(&ksock).into_owned();
    let us = String::from_utf8_lossy(&udp).into_owned();
    let rs = String::from_utf8_lossy(&reply).into_owned();
    let hs = String::from_utf8_lossy(&kh).into_owned();
    let ws = String::from_utf8_lossy(&w5).into_owned();
    vec![
        ("ksock_c_sha", crate::sha256::sha256_hex(&ksock) == KUR_KSOCK_C_SHA),
        ("net_udp_c_sha", crate::sha256::sha256_hex(&udp) == KUR_NET_UDP_C_SHA),
        ("reply_test_sha", crate::sha256::sha256_hex(&reply) == KUR_REPLY_TEST_SHA),
        ("ksock_h_sha", crate::sha256::sha256_hex(&kh) == KUR_KSOCK_H_SHA),
        ("w5100_s_sha", crate::sha256::sha256_hex(&w5) == KUR_W5100_SHA),
        (
            "ksock_marshal",
            ks.contains("parm[0] = op;")
                && ks.contains("parm[2] = (unsigned char)(unsigned)block;")
                && ks.contains("memcpy(block + 2, addr, 4);")
                && ks.contains("block[6] = (unsigned char)(port >> 8);")
                && ks.contains("parm[0] = NETOP_SSTAT;"),
        ),
        (
            "ksock_err",
            ks.contains("if (r & 0x100u)")
                && ks.contains("return maux_fail((unsigned char)r);")
                && ks.contains("if (result >= 0 || errno != EAGAIN || maux_nb_get(fd))"),
        ),
        (
            "udp_frame",
            us.contains("#define UDP_MAX_PAYLOAD 192")
                && us.contains("xact('U', 0, p, (unsigned char)n)")
                && us.contains("if (lasterr != UDP_ST_OK)")
                && us.contains("if (hn == 0 || hn > UDP_MAX_PAYLOAD - 2)")
                && us.contains("if (len > UDP_MAX_PAYLOAD - hn - 1)"),
        ),
        (
            "udp_caps_doc",
            hs.contains("512 bytes a call for TCP")
                && hs.contains("2048 bytes with the W5100 driver")
                && hs.contains("refused whole past it")
                && hs.contains("replies to the datagram's sender"),
        ),
        (
            "reply_vectors",
            rs.contains("net_ping_ex(\"4.2.2.1\", &rtt, ip, &has)")
                && rs.contains("rtt == 12")
                && rs.contains("ip[0] == 4 && ip[1] == 2")
                && rs.contains("{ 0x2C, 0x01 }")
                && rs.contains("rtt == 300")
                && rs.contains("g_status = 2;"),
        ),
        (
            "w5100_udp_cap",
            ws.contains("SK_UDP_CAP = 2048")
                && ws.contains("a datagram goes whole or not at all")
                && ws.contains("SK_CAP     = 512"),
        ),
        (
            "w5100_reply",
            ws.contains("@peerputs: lda peer,y")
                && ws.contains("cpy #6")
                && ws.contains("; the datagram: IP(4), port(2), length(2), data"),
        ),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        kur_tree()
            .map(|t| kur_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

// ---- shared pools (the case model carries indices into these) ----

/// Scripted `SYS_NET` results: success fds plus mapped error statuses.
pub const KUR_RES: [u32; 8] = [
    0x0003, 0x012F, 0x014D, 0x0142, 0x01E4, 0x01FF, 0x0000, 0x0145,
];
pub const KUR_TYPES: [u32; 4] = [1, 2, 0, 3];
pub const KUR_ADDRS: [[u8; 4]; 4] = [[10, 42, 0, 2], [0, 0, 0, 0], [255, 255, 255, 255], [1, 2, 3, 4]];
pub const KUR_PORTS: [u32; 4] = [0, 80, 6500, 65535];
pub const KUR_FDS: [u32; 4] = [0, 1, 4, 7];
pub const KUR_ACC1: [u32; 4] = [0x0003, 0x01E4, 0x0127, 0x00FF];
pub const KUR_ACC2: [u32; 3] = [0x01E4, 0x0003, 0x0142];
pub const KUR_XRET: [i32; 2] = [0, -1];
pub const KUR_LSTAT: [u32; 3] = [1, 0, 2];
pub const KUR_CAPLEN: [u32; 8] = [0, 1, 511, 512, 513, 2047, 2048, 2049];
pub const KUR_BUFHIS: [u32; 5] = [2, 1, 0xBF, 0xC0, 0xFF];
pub const KUR_BUFLOS: [u32; 3] = [0, 0xFF, 0x10];
pub const KUR_WLENS: [u32; 7] = [0, 1, 191, 192, 513, 2048, 2049];
pub const KUR_ROOMS: [u32; 6] = [0, 1, 100, 512, 2048, 65535];
pub const KUR_DGRAMS: [u32; 6] = [0, 1, 10, 100, 1034, 2048];
pub const KUR_CALLERS: [u32; 5] = [1, 10, 100, 512, 2060];
pub const KUR_SENDERS: [([u8; 4], u16); 3] =
    [([10, 44, 0, 9], 48879), ([192, 168, 1, 254], 512), ([0, 0, 0, 0], 1)];
pub const KUR_TBUF: [u32; 6] = [0, 1, 512, 513, 1000, 2048];
pub const KUR_TCALL: [u32; 5] = [1, 512, 513, 1000, 2048];
pub const KUR_REPLY_LENS: [u32; 6] = [0, 1, 2, 5, 6, 6];
pub const KUR_REPLY_STATUS: [u32; 2] = [1, 2];
pub const KUR_REPLIES: [[u8; 6]; 4] = [
    [12, 0, 4, 2, 2, 1],
    [0x2C, 0x01, 0, 0, 0, 0],
    [5, 0, 0, 0, 0, 0],
    [255, 255, 255, 255, 255, 255],
];

/// The hostport pool. Index 3/4 are the 191/190-byte boundaries
/// (`UDP_MAX_PAYLOAD - 2` = 190 still fits; past it is ENAMETOOLONG).
pub fn kur_hostport(c: u8) -> String {
    match c % 6 {
        0 => "10.42.0.1:6500".to_string(),
        1 => "h:1".to_string(),
        2 => String::new(),
        3 => format!("{}:1", "a".repeat(189)),
        4 => format!("{}:1", "a".repeat(188)),
        _ => "host.example.com:12345".to_string(),
    }
}

/// Payload length for a hostport of `hn` bytes: 0, 1, the largest that
/// fits one 192-byte frame, or one past it. Bit 2 asks for a NULL data
/// pointer (only meaningful with length 0).
pub fn kur_udp_len(hn: usize, d: u8) -> u32 {
    let maxfit = (192usize.saturating_sub(hn)).saturating_sub(1) as u32;
    match d & 3 {
        0 => 0,
        1 => 1,
        2 => maxfit,
        _ => maxfit + 1,
    }
}

fn hex(bytes: &[u8]) -> String {
    let mut s = String::with_capacity(bytes.len() * 2);
    for b in bytes {
        s.push_str(&format!("{b:02x}"));
    }
    s
}

/// The host `__osmaperrno` table entries the scripted statuses need
/// (sdk/maux/common/osmaperrno.c, host errno numbers).
fn mapped(code: u8) -> u32 {
    match code {
        0x00 => 0,
        0x27 | 0x51 | 0x5A => 5,          /* EIO */
        0x2F => 19,                       /* ENODEV */
        0x40 | 0x44 | 0x45 | 0x46 => 2,   /* ENOENT */
        0x42 | 0xE9 => 24,                /* EMFILE */
        0x4D | 0x4A | 0x4B | 0x52 | 0x53 | 0xE1 => 22, /* EINVAL */
        0x47 => 17,                       /* EEXIST */
        0x48 | 0x49 => 28,                /* ENOSPC */
        0x50 => 16,                       /* EBUSY */
        0x43 => 9,                        /* EBADF */
        0xE0 => 12,                       /* ENOMEM */
        0xE2 => 38,                       /* ENOSYS */
        0xE3 => 10,                       /* ECHILD */
        0xE4 => 11,                       /* EAGAIN */
        0xE5 => 32,                       /* EPIPE */
        0xE7 => 7,                        /* E2BIG */
        0xE8 => 4,                        /* EINTR */
        0xEB => 8,                        /* ENOEXEC */
        0xEC => 20,                       /* ENOTDIR */
        0xED => 21,                       /* EISDIR */
        0xEE => 39,                       /* ENOTEMPTY */
        0xEF => 30,                       /* EROFS */
        0xF1 => 1,                        /* EPERM */
        _ => 85,                          /* EUNKNOWN */
    }
}

fn k_ret_errno(res: u32) -> (i64, u32) {
    if res & 0x100u32 != 0 {
        (-1, mapped((res & 0xFF) as u8))
    } else {
        ((res & 0xFF) as i64, 999)
    }
}

fn block8(lport: u32, addr: &[u8; 4], port: u32) -> [u8; 8] {
    [
        (lport >> 8) as u8,
        lport as u8,
        addr[0],
        addr[1],
        addr[2],
        addr[3],
        (port >> 8) as u8,
        port as u8,
    ]
}

fn block_str(b: &[u8; 8]) -> String {
    b.iter().map(|x| x.to_string()).collect::<Vec<_>>().join(",")
}

// ---- driver transcription reference (w5100.s) ----

fn kur_cap(proto: u32) -> u32 {
    if proto == 2 { 2048 } else { 512 }
}

/// (carry, want); `buf + len` past $C000 (or a bad base) sets the carry.
fn kur_checkbuf(proto: u32, buf: u32, len: u32) -> (bool, u32) {
    if buf < 0x200 || buf > 0xBFFF || buf + len > 0xC000 {
        return (true, 0);
    }
    (false, len.min(kur_cap(proto)))
}

/// 0 = ok(moved), 1 = EINVAL, 2 = EAGAIN.
fn kur_write(proto: u32, len: u32, room: u32) -> (u32, u32) {
    if len == 0 {
        return (0, 0);
    }
    let (carry, want) = kur_checkbuf(proto, 0x3000, len);
    if carry {
        return (1, 0);
    }
    if proto == 2 {
        if len != want {
            return (1, 0);
        }
        if room < want {
            return (2, 0);
        }
        return (0, want);
    }
    if want == 0 || room == 0 {
        return (2, 0);
    }
    (0, room.min(want))
}

// ---- script + reference ----

fn render_script(case: &KurCase) -> String {
    let mut s = String::new();
    for i in &case.inputs {
        match i.kind {
            0 => {
                let res = KUR_RES[i.a as usize % KUR_RES.len()];
                let t = KUR_TYPES[i.b as usize % KUR_TYPES.len()];
                let addr = KUR_ADDRS[i.c as usize % KUR_ADDRS.len()];
                let port = KUR_PORTS[(i.d as usize) % KUR_PORTS.len()];
                let lport = KUR_PORTS[((i.d as usize) >> 2) % KUR_PORTS.len()];
                s.push_str(&format!(
                    "O {res} {t} {} {} {} {} {port} {lport}\n",
                    addr[0], addr[1], addr[2], addr[3]
                ));
            }
            1 => {
                let res = KUR_RES[i.a as usize % KUR_RES.len()];
                let lport = KUR_PORTS[i.b as usize % KUR_PORTS.len()];
                s.push_str(&format!("L {res} {lport}\n"));
            }
            2 => {
                let nb = i.a % 2;
                let pollf = i.b % 2;
                let r1 = KUR_ACC1[i.c as usize % KUR_ACC1.len()];
                let r2 = KUR_ACC2[i.d as usize % KUR_ACC2.len()];
                let fd = KUR_FDS[(i.c as usize + i.d as usize) % KUR_FDS.len()];
                s.push_str(&format!("A {nb} {pollf} {r1} {r2} {fd}\n"));
            }
            3 => {
                let res = KUR_RES[i.a as usize % KUR_RES.len()];
                let fd = KUR_FDS[i.b as usize % KUR_FDS.len()];
                s.push_str(&format!("S {res} {fd}\n"));
            }
            4 => {
                let xret = KUR_XRET[i.a as usize % KUR_XRET.len()];
                let status = KUR_LSTAT[i.b as usize % KUR_LSTAT.len()];
                let hp = kur_hostport(i.c);
                let len = kur_udp_len(hp.len(), i.d);
                let null = u32::from(i.d & 4 != 0);
                let hx = if hp.is_empty() { "-".to_string() } else { hex(hp.as_bytes()) };
                s.push_str(&format!("U {xret} {status} {hx} {len} {null}\n"));
            }
            5 => {
                let proto = [1u32, 2][i.a as usize % 2];
                let len = KUR_CAPLEN[i.b as usize % KUR_CAPLEN.len()];
                let buf = (KUR_BUFHIS[i.c as usize % KUR_BUFHIS.len()] << 8)
                    | KUR_BUFLOS[i.d as usize % KUR_BUFLOS.len()];
                s.push_str(&format!("D {proto} {len} {buf}\n"));
            }
            6 => {
                let proto = [1u32, 2][i.a as usize % 2];
                let len = KUR_WLENS[i.b as usize % KUR_WLENS.len()];
                let room = KUR_ROOMS[i.c as usize % KUR_ROOMS.len()];
                s.push_str(&format!("W {proto} {len} {room}\n"));
            }
            7 => {
                let dgram = KUR_DGRAMS[i.a as usize % KUR_DGRAMS.len()];
                let caller = KUR_CALLERS[i.b as usize % KUR_CALLERS.len()];
                let (ip, port) = KUR_SENDERS[i.c as usize % KUR_SENDERS.len()];
                s.push_str(&format!(
                    "G {dgram} {caller} {} {} {} {} {port}\n",
                    ip[0], ip[1], ip[2], ip[3]
                ));
            }
            8 => {
                let buffered = KUR_TBUF[i.a as usize % KUR_TBUF.len()];
                let caller = KUR_TCALL[i.b as usize % KUR_TCALL.len()];
                s.push_str(&format!("Q {buffered} {caller}\n"));
            }
            _ => {
                let len = KUR_REPLY_LENS[i.a as usize % KUR_REPLY_LENS.len()];
                let status = KUR_REPLY_STATUS[i.b as usize % KUR_REPLY_STATUS.len()];
                let r = KUR_REPLIES[i.c as usize % KUR_REPLIES.len()];
                s.push_str(&format!(
                    "K {len} {status} {} {} {} {} {} {}\n",
                    r[0], r[1], r[2], r[3], r[4], r[5]
                ));
            }
        }
    }
    s
}

/// The per-input failure label: the contract family a mismatch on this
/// record belongs to (finer than the broad checks: a failed open is
/// either a marshal or a mapped error; a UDP send is either a bounds
/// refusal or an emitted frame).
fn input_sig(i: &KurInput) -> &'static str {
    match i.kind {
        0 => {
            let res = KUR_RES[i.a as usize % KUR_RES.len()];
            if res & 0x100u32 != 0 {
                "kur:ksock_err"
            } else {
                "kur:ksock_open"
            }
        }
        4 => {
            let hp = kur_hostport(i.c);
            let hn = hp.len();
            let len = kur_udp_len(hn, i.d);
            let bounds = if hp.is_empty() || hn > 190 {
                true
            } else {
                len as usize > 192 - hn - 1
            };
            if bounds {
                "kur:udp_bounds"
            } else {
                "kur:udp_frame"
            }
        }
        _ => check_sig(i.kind),
    }
}

fn check_sig(kind: u8) -> &'static str {
    match kind {
        0 => "kur:ksock_open",
        1 => "kur:ksock_listen",
        2 => "kur:accept",
        3 => "kur:ksock_status",
        4 => "kur:udp_frame",
        5 => "kur:cap",
        6 => "kur:write",
        7 => "kur:read_udp",
        8 => "kur:read_tcp",
        _ => "kur:reply",
    }
}

fn ref_line(i: &KurInput, block: &mut [u8; 8]) -> String {
    match i.kind {
        0 => {
            let res = KUR_RES[i.a as usize % KUR_RES.len()];
            let t = KUR_TYPES[i.b as usize % KUR_TYPES.len()];
            let addr = KUR_ADDRS[i.c as usize % KUR_ADDRS.len()];
            let port = KUR_PORTS[(i.d as usize) % KUR_PORTS.len()];
            let lport = KUR_PORTS[((i.d as usize) >> 2) % KUR_PORTS.len()];
            let (ret, errno) = k_ret_errno(res);
            *block = block8(lport, &addr, port);
            format!(
                "R o ret={ret} errno={errno} call=28 op=7 type={t} block={} ptrmatch=1",
                block_str(block)
            )
        }
        1 => {
            let res = KUR_RES[i.a as usize % KUR_RES.len()];
            let lport = KUR_PORTS[i.b as usize % KUR_PORTS.len()];
            let (ret, errno) = k_ret_errno(res);
            block[0] = (lport >> 8) as u8;
            block[1] = lport as u8;
            format!(
                "R l ret={ret} errno={errno} call=28 op=9 type=1 block={} ptrmatch=1",
                block_str(block)
            )
        }
        2 => {
            let nb = (i.a % 2) as i64;
            let pollf = i.b % 2;
            let r1 = KUR_ACC1[i.c as usize % KUR_ACC1.len()];
            let r2 = KUR_ACC2[i.d as usize % KUR_ACC2.len()];
            let fd = KUR_FDS[(i.c as usize + i.d as usize) % KUR_FDS.len()];
            let seq = [r1, r2, 0x0003u32];
            let mut calls = 0usize;
            let mut polls = 0usize;
            let mut errno = 999u32;
            let mut ret: i64 = -1;
            let mut used: Vec<u32> = Vec::new();
            for &r in seq.iter() {
                calls += 1;
                used.push(r);
                if r & 0x100u32 == 0 {
                    ret = (r & 0xFF) as i64;
                    break;
                }
                errno = mapped((r & 0xFF) as u8);
                if errno != 11 || nb != 0 {
                    ret = -1;
                    break;
                }
                polls += 1;
                if pollf != 0 {
                    errno = 5;
                    ret = -1;
                    break;
                }
            }
            let seqs = used.iter().map(|x| x.to_string()).collect::<Vec<_>>().join(",");
            format!("R a ret={ret} errno={errno} calls={calls} polls={polls} seq={seqs} fd={fd}")
        }
        3 => {
            let res = KUR_RES[i.a as usize % KUR_RES.len()];
            let fd = KUR_FDS[i.b as usize % KUR_FDS.len()];
            let (ret, errno) = k_ret_errno(res);
            format!("R s ret={ret} errno={errno} call=28 op=8 fd={fd}")
        }
        4 => {
            let xret = KUR_XRET[i.a as usize % KUR_XRET.len()];
            let status = KUR_LSTAT[i.b as usize % KUR_LSTAT.len()];
            let hp = kur_hostport(i.c);
            let hn = hp.len();
            let len = kur_udp_len(hn, i.d);
            let (mut ret, mut errno) = (0i64, 999u32);
            let (mut xcmd, mut xlen, mut frame) = (0u32, 0u32, "-".to_string());
            if hp.is_empty() {
                ret = -1;
                errno = 22;
            } else if hn > 190 {
                ret = -1;
                errno = 36;
            } else if len as usize > 192 - hn - 1 {
                ret = -1;
                errno = 22;
            } else {
                xcmd = 85;
                xlen = (hn + 1) as u32 + len;
                let mut bytes: Vec<u8> = hp.bytes().collect();
                bytes.push(0);
                for k in 0..len {
                    bytes.push(((k * 7 + 3) & 0xFF) as u8);
                }
                frame = hex(&bytes);
                if xret < 0 || status != 1 {
                    ret = -1;
                    errno = 5;
                }
            }
            format!("R u ret={ret} errno={errno} xcmd={xcmd} xlen={xlen} hp={hp} frame={frame}")
        }
        5 => {
            let proto = [1u32, 2][i.a as usize % 2];
            let len = KUR_CAPLEN[i.b as usize % KUR_CAPLEN.len()];
            let buf = (KUR_BUFHIS[i.c as usize % KUR_BUFHIS.len()] << 8)
                | KUR_BUFLOS[i.d as usize % KUR_BUFLOS.len()];
            let (carry, want) = kur_checkbuf(proto, buf, len);
            format!("R d carry={} want={}", u32::from(carry), if carry { 0 } else { want })
        }
        6 => {
            let proto = [1u32, 2][i.a as usize % 2];
            let len = KUR_WLENS[i.b as usize % KUR_WLENS.len()];
            let room = KUR_ROOMS[i.c as usize % KUR_ROOMS.len()];
            let (r, moved) = kur_write(proto, len, room);
            let code = match r {
                0 => "ok",
                1 => "einval",
                _ => "eagain",
            };
            format!("R w code={code} moved={}", if r == 0 { moved } else { 0 })
        }
        7 => {
            let dgram = KUR_DGRAMS[i.a as usize % KUR_DGRAMS.len()];
            let caller = KUR_CALLERS[i.b as usize % KUR_CALLERS.len()];
            let (ip, port) = KUR_SENDERS[i.c as usize % KUR_SENDERS.len()];
            if caller == 0 {
                return "R g code=nothing moved=0 drop=0 peer=-".to_string();
            }
            let want = caller.min(2048);
            let moved = want.min(dgram);
            let drop = dgram - moved;
            let peer = [ip[0], ip[1], ip[2], ip[3], (port >> 8) as u8, port as u8];
            format!(
                "R g code=ok moved={moved} drop={drop} peer={},{},{},{},{},{}",
                peer[0], peer[1], peer[2], peer[3], peer[4], peer[5]
            )
        }
        8 => {
            let buffered = KUR_TBUF[i.a as usize % KUR_TBUF.len()];
            let caller = KUR_TCALL[i.b as usize % KUR_TCALL.len()];
            if caller == 0 {
                "R q code=nothing moved=0".to_string()
            } else {
                let moved = caller.min(512).min(buffered);
                format!("R q code=ok moved={moved}")
            }
        }
        _ => {
            let len = KUR_REPLY_LENS[i.a as usize % KUR_REPLY_LENS.len()];
            let status = KUR_REPLY_STATUS[i.b as usize % KUR_REPLY_STATUS.len()];
            let r = KUR_REPLIES[i.c as usize % KUR_REPLIES.len()];
            let mut ret = 0i64;
            let mut rtt = 99u32;
            let mut has = 0u32;
            let mut ip = [0u8; 4];
            if status != 1 {
                ret = -1;
            } else {
                if len >= 2 {
                    rtt = r[0] as u32 | ((r[1] as u32) << 8);
                }
                if len >= 6 {
                    has = 1;
                    ip.copy_from_slice(&r[2..6]);
                }
            }
            format!(
                "R k ret={ret} rtt={rtt} has={has} ip={},{},{},{}",
                ip[0], ip[1], ip[2], ip[3]
            )
        }
    }
}

// ---- build + mutations ----

/// One mutation of the device under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum KurMut {
    Clean,
    UdpCap191,
    HostportGe,
    PayloadGe,
    StatusIgnored,
    WrongFrame,
    NoNul,
    EmptyHostOk,
    NullDataOk,
    PortSwap,
    ErrBit80,
    OpOff,
    AcceptGate,
    SstatWrong,
    AddrMissing,
    UdpCap512,
    UdpWholeOff,
    NoPeerPut,
    TruncWant,
    TcpCap2048,
    ReplyRttSwap,
    ReplyIpStart1,
    ReplyShortSets,
    ReplyStatusIgnored,
}

pub const KUR_MUTATIONS: [KurMut; 23] = [
    KurMut::UdpCap191,
    KurMut::HostportGe,
    KurMut::PayloadGe,
    KurMut::StatusIgnored,
    KurMut::WrongFrame,
    KurMut::NoNul,
    KurMut::EmptyHostOk,
    KurMut::NullDataOk,
    KurMut::PortSwap,
    KurMut::ErrBit80,
    KurMut::OpOff,
    KurMut::AcceptGate,
    KurMut::SstatWrong,
    KurMut::AddrMissing,
    KurMut::UdpCap512,
    KurMut::UdpWholeOff,
    KurMut::NoPeerPut,
    KurMut::TruncWant,
    KurMut::TcpCap2048,
    KurMut::ReplyRttSwap,
    KurMut::ReplyIpStart1,
    KurMut::ReplyShortSets,
    KurMut::ReplyStatusIgnored,
];

impl KurMut {
    fn tag(self) -> &'static str {
        match self {
            KurMut::Clean => "clean",
            KurMut::UdpCap191 => "udp-cap-191",
            KurMut::HostportGe => "hostport-ge",
            KurMut::PayloadGe => "payload-ge",
            KurMut::StatusIgnored => "status-ignored",
            KurMut::WrongFrame => "wrong-frame",
            KurMut::NoNul => "no-nul",
            KurMut::EmptyHostOk => "empty-host-ok",
            KurMut::NullDataOk => "null-data-ok",
            KurMut::PortSwap => "port-swap",
            KurMut::ErrBit80 => "err-bit-80",
            KurMut::OpOff => "op-off",
            KurMut::AcceptGate => "accept-gate",
            KurMut::SstatWrong => "sstat-wrong",
            KurMut::AddrMissing => "addr-missing",
            KurMut::UdpCap512 => "udp-cap-512",
            KurMut::UdpWholeOff => "udp-whole-off",
            KurMut::NoPeerPut => "no-peer-put",
            KurMut::TruncWant => "trunc-want",
            KurMut::TcpCap2048 => "tcp-cap-2048",
            KurMut::ReplyRttSwap => "reply-rtt-swap",
            KurMut::ReplyIpStart1 => "reply-ip-start1",
            KurMut::ReplyShortSets => "reply-short-sets",
            KurMut::ReplyStatusIgnored => "reply-status-ignored",
        }
    }
    fn index(self) -> usize {
        match self {
            KurMut::Clean => 0,
            KurMut::UdpCap191 => 1,
            KurMut::HostportGe => 2,
            KurMut::PayloadGe => 3,
            KurMut::StatusIgnored => 4,
            KurMut::WrongFrame => 5,
            KurMut::NoNul => 6,
            KurMut::EmptyHostOk => 7,
            KurMut::NullDataOk => 8,
            KurMut::PortSwap => 9,
            KurMut::ErrBit80 => 10,
            KurMut::OpOff => 11,
            KurMut::AcceptGate => 12,
            KurMut::SstatWrong => 13,
            KurMut::AddrMissing => 14,
            KurMut::UdpCap512 => 15,
            KurMut::UdpWholeOff => 16,
            KurMut::NoPeerPut => 17,
            KurMut::TruncWant => 18,
            KurMut::TcpCap2048 => 19,
            KurMut::ReplyRttSwap => 20,
            KurMut::ReplyIpStart1 => 21,
            KurMut::ReplyShortSets => 22,
            KurMut::ReplyStatusIgnored => 23,
        }
    }
}

fn patch(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

fn patch_all(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits == 0 {
        return Err(format!("{what} mutation site missing"));
    }
    Ok(text.replace(needle, repl))
}

const KUR_HARNESS: &str = include_str!("ksock_udp_reply/harness.c");

fn build_dir(mode: KurMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-kur-{}-{}", std::process::id(), mode.tag())))
}

fn build_exe(mode: KurMut) -> Result<PathBuf, String> {
    let tree = kur_tree()?;
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let read = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let mut ksock = read(KUR_KSOCK_C_REL)?;
    let mut udp = read(KUR_NET_UDP_C_REL)?;
    let mut harness = KUR_HARNESS.to_string();
    match mode {
        KurMut::Clean => {}
        KurMut::UdpCap191 => {
            udp = patch(&udp, "#define UDP_MAX_PAYLOAD 192", "#define UDP_MAX_PAYLOAD 191", "UdpCap191")?;
        }
        KurMut::HostportGe => {
            udp = patch(
                &udp,
                "if (hn == 0 || hn > UDP_MAX_PAYLOAD - 2)",
                "if (hn == 0 || hn >= UDP_MAX_PAYLOAD - 2) /* A2-1323 mutation */",
                "HostportGe",
            )?;
        }
        KurMut::PayloadGe => {
            udp = patch(
                &udp,
                "if (len > UDP_MAX_PAYLOAD - hn - 1)",
                "if (len >= UDP_MAX_PAYLOAD - hn - 1) /* A2-1323 mutation */",
                "PayloadGe",
            )?;
        }
        KurMut::StatusIgnored => {
            udp = patch(&udp, "if (lasterr != UDP_ST_OK)", "if (0) /* A2-1323 mutation */", "StatusIgnored")?;
        }
        KurMut::WrongFrame => {
            udp = patch(
                &udp,
                "xact('U', 0, p, (unsigned char)n)",
                "xact('T', 0, p, (unsigned char)n) /* A2-1323 mutation */",
                "WrongFrame",
            )?;
        }
        KurMut::NoNul => {
            udp = patch(&udp, "p[hn] = '\\0';", "p[hn] = 0x7F; /* A2-1323 mutation */", "NoNul")?;
        }
        KurMut::EmptyHostOk => {
            udp = patch(
                &udp,
                "if (!hostport || !*hostport) {",
                "if (!hostport) { /* A2-1323 mutation */",
                "EmptyHostOk",
            )?;
        }
        KurMut::NullDataOk => {
            udp = patch(
                &udp,
                "if (data == 0 && len != 0) {",
                "if (data == 0) { /* A2-1323 mutation */",
                "NullDataOk",
            )?;
        }
        KurMut::PortSwap => {
            ksock = patch(
                &ksock,
                "    block[0] = (unsigned char)(lport >> 8);\n    block[1] = (unsigned char)lport;",
                "    block[0] = (unsigned char)lport;\n    block[1] = (unsigned char)(lport >> 8); /* A2-1323 mutation */",
                "PortSwap",
            )?;
        }
        KurMut::ErrBit80 => {
            ksock = patch_all(
                &ksock,
                "if (r & 0x100u)",
                "if (r & 0x80u) /* A2-1323 mutation */",
                "ErrBit80",
            )?;
        }
        KurMut::OpOff => {
            ksock = patch(
                &ksock,
                "parm[0] = op;",
                "parm[0] = (unsigned char)(op + 1); /* A2-1323 mutation */",
                "OpOff",
            )?;
        }
        KurMut::AcceptGate => {
            ksock = patch(
                &ksock,
                "if (result >= 0 || errno != EAGAIN || maux_nb_get(fd))",
                "if (result >= 0 || errno != EAGAIN) /* A2-1323 mutation */",
                "AcceptGate",
            )?;
        }
        KurMut::SstatWrong => {
            ksock = patch(
                &ksock,
                "parm[0] = NETOP_SSTAT;",
                "parm[0] = NETOP_SOCK; /* A2-1323 mutation */",
                "SstatWrong",
            )?;
        }
        KurMut::AddrMissing => {
            ksock = patch(
                &ksock,
                "memcpy(block + 2, addr, 4);",
                "memcpy(block + 2, addr, 3); /* A2-1323 mutation */",
                "AddrMissing",
            )?;
        }
        KurMut::UdpCap512 => {
            harness = patch(
                &harness,
                "#define SK_UDP_CAP 2048",
                "#define SK_UDP_CAP 512 /* A2-1323 mutation */",
                "UdpCap512",
            )?;
        }
        KurMut::UdpWholeOff => {
            harness = patch(
                &harness,
                "if (len != want) /* a datagram goes whole or not at all */",
                "if (0) /* A2-1323 mutation */",
                "UdpWholeOff",
            )?;
        }
        KurMut::NoPeerPut => {
            harness = patch(
                &harness,
                "memcpy(peer, ip, 4);",
                "memset(peer, 0, 4); (void)ip; /* A2-1323 mutation */",
                "NoPeerPut",
            )?;
        }
        KurMut::TruncWant => {
            harness = patch(
                &harness,
                "*moved = want < dgram ? want : dgram;",
                "*moved = want; /* A2-1323 mutation */",
                "TruncWant",
            )?;
        }
        KurMut::TcpCap2048 => {
            harness = patch(
                &harness,
                "#define SK_CAP 512",
                "#define SK_CAP 2048 /* A2-1323 mutation */",
                "TcpCap2048",
            )?;
        }
        KurMut::ReplyRttSwap => {
            harness = patch(
                &harness,
                "*rtt = (unsigned)r[0] | ((unsigned)r[1] << 8);",
                "*rtt = (unsigned)r[1] | ((unsigned)r[0] << 8); /* A2-1323 mutation */",
                "ReplyRttSwap",
            )?;
        }
        KurMut::ReplyIpStart1 => {
            harness = patch(
                &harness,
                "memcpy(ip, r + 2, 4);",
                "memcpy(ip, r + 1, 4); /* A2-1323 mutation */",
                "ReplyIpStart1",
            )?;
        }
        KurMut::ReplyShortSets => {
            harness = patch(&harness, "if (len >= 2)", "if (len >= 1) /* A2-1323 mutation */", "ReplyShortSets")?;
        }
        KurMut::ReplyStatusIgnored => {
            harness = patch(
                &harness,
                "    if (status != 1)\n        return -1;",
                "    (void)status; if (0) /* A2-1323 mutation */\n        return -1;",
                "ReplyStatusIgnored",
            )?;
        }
    }
    std::fs::write(dir.join("harness.c"), &harness).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("ksock.c"), &ksock).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("net_udp.c"), &udp).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("kur_driver");
    let st = Command::new(&gcc)
        .args([
            "-std=c99",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wno-pointer-to-int-cast",
            "-O2",
            "-D_HAVE_size_t",
            "-I",
        ])
        .arg(tree.join("sdk/maux/include"))
        .arg("-I")
        .arg(tree.join("sdk/maux/common"))
        .arg("-o")
        .arg(&exe)
        .arg(dir.join("harness.c"))
        .arg(tree.join("sdk/maux/common/osmaperrno.c"))
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc ksock_udp_reply ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: KurMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 24] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

fn run_script(exe: &Path, script: &str) -> Result<Vec<u8>, String> {
    use std::io::Write as _;
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn ksock_udp_reply harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write ksock_udp_reply harness: {e}"))?;
    let out = child
        .wait_with_output()
        .map_err(|e| format!("wait ksock_udp_reply harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "ksock_udp_reply harness exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(out.stdout)
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct KurChecks {
    pub ksock_open: bool,
    pub ksock_listen: bool,
    pub accept: bool,
    pub ksock_status: bool,
    pub udp_frame: bool,
    pub cap: bool,
    pub write: bool,
    pub read_udp: bool,
    pub read_tcp: bool,
    pub reply: bool,
    pub pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct KurRun {
    pub checks: KurChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub inputs: usize,
    pub records: usize,
    #[serde(skip)]
    pub dut: Vec<String>,
    #[serde(skip)]
    pub refs: Vec<String>,
}

fn compute_checks(dut: &[String], refs: &[String], replay: bool, pin: bool, kinds: &[u8]) -> KurChecks {
    let mut c = KurChecks { replay, pin, ..Default::default() };
    if dut.len() != refs.len() {
        return c;
    }
    c.ksock_open = true;
    c.ksock_listen = true;
    c.accept = true;
    c.ksock_status = true;
    c.udp_frame = true;
    c.cap = true;
    c.write = true;
    c.read_udp = true;
    c.read_tcp = true;
    c.reply = true;
    for (i, (d, r)) in dut.iter().zip(refs.iter()).enumerate() {
        if d == r {
            continue;
        }
        match kinds.get(i).copied().unwrap_or(255) {
            0 => c.ksock_open = false,
            1 => c.ksock_listen = false,
            2 => c.accept = false,
            3 => c.ksock_status = false,
            4 => c.udp_frame = false,
            5 => c.cap = false,
            6 => c.write = false,
            7 => c.read_udp = false,
            8 => c.read_tcp = false,
            9 => c.reply = false,
            _ => {
                c.ksock_open = false;
                c.ksock_listen = false;
                c.accept = false;
                c.ksock_status = false;
                c.udp_frame = false;
                c.cap = false;
                c.write = false;
                c.read_udp = false;
                c.read_tcp = false;
                c.reply = false;
            }
        }
    }
    c
}

pub fn run_kur(case: &KurCase, mode: KurMut) -> Result<KurRun, String> {
    if !case.in_support() {
        return Err("ksock_udp_reply case out of support".into());
    }
    let exe = exe(mode)?;
    let script = render_script(case);
    let out1 = run_script(exe, &script)?;
    let out2 = run_script(exe, &script)?;
    let replay = out1 == out2;
    let dut: Vec<String> = String::from_utf8_lossy(&out1).lines().map(str::to_string).collect();
    let mut block = [0u8; 8];
    let refs: Vec<String> = case.inputs.iter().map(|i| ref_line(i, &mut block)).collect();
    let kinds: Vec<u8> = case.inputs.iter().map(|i| i.kind).collect();
    let checks = compute_checks(&dut, &refs, replay, pins_ok(), &kinds);
    let labels: Vec<&'static str> = case.inputs.iter().map(input_sig).collect();
    let mut sig: Option<String> = None;
    if dut.len() != refs.len() {
        sig = Some("kur:records".into());
    } else {
        for (i, (d, r)) in dut.iter().zip(refs.iter()).enumerate() {
            if d != r {
                sig = Some(labels[i].to_string());
                break;
            }
        }
    }
    if sig.is_none() && !checks.pin {
        sig = Some("kur:pin".into());
    }
    if sig.is_none() && !checks.replay {
        sig = Some("kur:replay".into());
    }
    Ok(KurRun {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        inputs: case.inputs.len(),
        records: dut.len(),
        dut,
        refs,
    })
}

/// A field-by-field mismatch report (test failures and evidence).
pub fn diff_report(case: &KurCase) -> Result<String, String> {
    let run = run_kur(case, KurMut::Clean)?;
    let mut rep = String::new();
    if run.dut.len() != run.refs.len() {
        rep.push_str(&format!("records: {} vs {}\n", run.dut.len(), run.refs.len()));
    }
    for (i, (d, r)) in run.dut.iter().zip(run.refs.iter()).enumerate() {
        if d != r {
            rep.push_str(&format!("rec[{i}] DUT {d}\n     ref {r}\n"));
        }
        if rep.len() > 8000 {
            rep.push_str("... (truncated)\n");
            break;
        }
    }
    if rep.is_empty() {
        rep.push_str("no differences\n");
    }
    Ok(rep)
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (a UDP write past the cap silently truncating instead of EINVAL).
pub fn run_kur_clean(case: &KurCase, mutate: bool) -> Result<KurRun, String> {
    run_kur(case, if mutate { KurMut::UdpWholeOff } else { KurMut::Clean })
}

/// The maximum inputs the case model allows (witness bundle needs 18).
pub const KUR_CAP: usize = crate::case::KUR_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;
    use crate::case::kur_witness_inputs;

    #[test]
    fn pins_pass_on_the_pinned_tree() {
        let tree = kur_tree().expect("pinned a2-1321 tree");
        let pins = kur_pins(&tree);
        let missing: Vec<&str> = pins.iter().filter(|(_, ok)| !*ok).map(|(n, _)| *n).collect();
        assert!(missing.is_empty(), "pins failed: {missing:?}");
    }

    #[test]
    fn clean_pins_pass_on_witnesses() {
        let case = KurCase { inputs: kur_witness_inputs() };
        let run = run_kur(&case, KurMut::Clean).expect("clean run");
        assert!(run.passed, "{}", diff_report(&case).unwrap());
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = KurCase { inputs: kur_witness_inputs() };
        let clean = run_kur(&case, KurMut::Clean).expect("clean run");
        assert!(clean.passed, "{}", diff_report(&case).unwrap());
        let mut sigs = std::collections::BTreeSet::new();
        let mut survivors = Vec::new();
        for m in KUR_MUTATIONS {
            let run = run_kur(&case, m).expect("mutant run");
            if run.passed {
                survivors.push(m.tag());
            } else if let Some(s) = &run.failure_signature {
                sigs.insert(s.clone());
            }
        }
        assert!(survivors.is_empty(), "mutations survived: {survivors:?}");
        assert!(sigs.len() >= 10, "distinct signatures: {sigs:?}");
    }
}
