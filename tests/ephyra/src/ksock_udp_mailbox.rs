//! ROCK Slice 57 `ksock_udp_mailbox` (A2-1327): pin the
//! `ksock`/`w5100` 255-byte UDP mailbox and `poll()` contract
//! from the read-only A2-1321 tree (`645ef55a`, sibling default
//! for `$A2_KSOCK_TREE`): `sdk/maux/include/ksock.h`, the W5100
//! micro-driver mailbox (`w5100-abi.md`, `w5100.s`), and the
//! socket-driver ABI (`sock-abi.md`). The mailbox layer caps
//! every transfer at 255 bytes (byte 30: send length or receive
//! capacity, 0-255; reason 7 leaves an oversized datagram
//! pending whole), while the socket layer above it chunks
//! larger UDP datagrams (up to 2048) and answers "would wait"
//! (`$E4`/EAGAIN) so `poll()` readiness, not blocking, drives
//! the caller. The driver host-transcribes the mailbox receive
//! and send guards and the ksock_stat readiness bits;
//! independent Rust models predict them.

use crate::case::{KumCase, KumInput, KUM_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const KSOCK_H_SHA: &str = "5731c938f11ca6511599dad245bdff40b9459b44070dd239771c01aa5511d883";
const W5100_S_SHA: &str = "3f75353c987f97141dd573eef77428a98730903f59373e15ae4329bad9ce95f1";
const W5100_ABI_SHA: &str = "52df11cebd6b1965dfebe340f5969bc6edac66a8f333ed27305bc814b9d5f07b";
const SOCK_ABI_SHA: &str = "16bfbc0adffa0c739ef2c7d63dc819536330a365af97fcba3d444a8ce9524d44";
const SOCK_INC_SHA: &str = "bdb021761647f6661b32fcc338da87e95b8fe66719d28451ff46e437841a28a4";
const KSOCKT_SHA: &str = "9c684fdb32bdc6b92a01316779ae219c73d60b20a5d892a796c9d78dad229f14";

/// Resolve the pinned a2-1321 tree (`$A2_KSOCK_TREE`, sibling
/// `a2-1321`, then root) by the `ksock.h` pin.
pub fn kum_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_KSOCK_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1321"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if crate::sha256::sha256_hex(&std::fs::read(p.join("sdk/maux/include/ksock.h")).unwrap_or_default()) == KSOCK_H_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned ksock tree ({}); set A2_KSOCK_TREE", tried.join(", ")))
}

/// Fail-closed source pins against the pinned a2-1321 bytes.
pub fn kum_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (kh, ws, wa, sa, si, kt) = (
        rd("sdk/maux/include/ksock.h"),
        rd("os/maux/direct/drv/w5100.s"),
        rd("os/maux/direct/drv/w5100-abi.md"),
        rd("os/maux/direct/drv/sock-abi.md"),
        rd("os/maux/direct/drv/sock.inc"),
        rd("os/maux/direct/test/ksockt.c"),
    );
    let t = |b: &[u8]| String::from_utf8_lossy(b).into_owned();
    let (khs, wss, was, sas) = (t(&kh), t(&ws), t(&wa), t(&sa));
    vec![
        ("ksock_h_sha", crate::sha256::sha256_hex(&kh) == KSOCK_H_SHA),
        ("w5100_s_sha", crate::sha256::sha256_hex(&ws) == W5100_S_SHA),
        ("w5100_abi_sha", crate::sha256::sha256_hex(&wa) == W5100_ABI_SHA),
        ("sock_abi_sha", crate::sha256::sha256_hex(&sa) == SOCK_ABI_SHA),
        ("sock_inc_sha", crate::sha256::sha256_hex(&si) == SOCK_INC_SHA),
        ("ksockt_sha", crate::sha256::sha256_hex(&kt) == KSOCKT_SHA),
        ("ksock_udp2", khs.contains("#define KSOCK_UDP 2")),
        ("ksock_in_bit", khs.contains("#define KSOCK_IN    0x01")),
        ("ksock_hup_bit", khs.contains("#define KSOCK_HUP   0x04")),
        ("ksock_255_old", khs.contains("cap a UDP datagram at 255 bytes")),
        ("ksock_nonblock", khs.contains("O_NONBLOCK works")),
        ("abi_largest255", was.contains("The largest transfer is 255 bytes.")),
        ("abi_complete_datagram", was.contains("UDP receives a complete datagram only")),
        ("abi_reason7_pending", was.contains("remains pending (reason 7)")),
        ("abi_byte30", was.contains("send length or receive capacity, 0\u{2013}255")),
        ("sock_would_wait", sas.contains("$E4` would wait")),
        ("sock_datagram_long", sas.contains("datagram too long")),
        ("sock_2048", sas.contains("UDP datagram up to 2048 bytes")),
        ("w5100_mailbox255", wss.contains("mailbox supports packets up to 255 bytes")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| kum_tree().map(|t| kum_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the host driver transcription (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum KumMut {
    Clean,
    RecvAccept256,
    RecvTruncate,
    SendAcceptOver255,
    SendPartialOnRefuse,
    ZeroLenRefused,
    PollEmptyReady,
    UnboundAccepted,
    StatusInClear,
    HupDropped,
    RecvConsumesOnRefuse,
}

pub const KUM_MUTATIONS: [KumMut; 10] = [
    KumMut::RecvAccept256,
    KumMut::RecvTruncate,
    KumMut::SendAcceptOver255,
    KumMut::SendPartialOnRefuse,
    KumMut::ZeroLenRefused,
    KumMut::PollEmptyReady,
    KumMut::UnboundAccepted,
    KumMut::StatusInClear,
    KumMut::HupDropped,
    KumMut::RecvConsumesOnRefuse,
];

impl KumMut {
    fn tag(self) -> &'static str {
        match self {
            KumMut::Clean => "clean",
            KumMut::RecvAccept256 => "recv-accept256",
            KumMut::RecvTruncate => "recv-truncate",
            KumMut::SendAcceptOver255 => "send-accept-over255",
            KumMut::SendPartialOnRefuse => "send-partial-on-refuse",
            KumMut::ZeroLenRefused => "zero-len-refused",
            KumMut::PollEmptyReady => "poll-empty-ready",
            KumMut::UnboundAccepted => "unbound-accepted",
            KumMut::StatusInClear => "status-in-clear",
            KumMut::HupDropped => "hup-dropped",
            KumMut::RecvConsumesOnRefuse => "recv-consumes-on-refuse",
        }
    }
    fn index(self) -> usize {
        match self {
            KumMut::Clean => 0,
            KumMut::RecvAccept256 => 1,
            KumMut::RecvTruncate => 2,
            KumMut::SendAcceptOver255 => 3,
            KumMut::SendPartialOnRefuse => 4,
            KumMut::ZeroLenRefused => 5,
            KumMut::PollEmptyReady => 6,
            KumMut::UnboundAccepted => 7,
            KumMut::StatusInClear => 8,
            KumMut::HupDropped => 9,
            KumMut::RecvConsumesOnRefuse => 10,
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

/// Host transcription of the w5100 mailbox guards (op 5 receive:
/// whole datagram only, at most 255 and fitting capacity, else
/// reason 7 and the datagram stays pending; op 4 send: at most
/// 255 queued whole) and ksock_stat readiness (IN/HUP bits).
/// Ops on stdin:
///   R <len> <cap>  -> R <ok|refused> <moved> <pending_after>
///   S <len> <room> -> R <ok|refused> <moved>
///   P <bound> <queued> <closed> -> R <pollin|invalid> <status>
const DRIVER_C: &str = r##"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void op_recv(int len, int cap){
    if (len <= 255 && len <= cap) {          /* kum-recv-accept */
        if (len == 0) { /* kum-zero-slot */ }
        printf("R ok %d 0\n", len);
    } else {
        printf("R refused 0 1\n");          /* kum-refuse-pending */
    }
}
static void op_send(int len, int room){
    if (len <= 255 && len <= room) {         /* kum-send-accept */
        printf("R ok %d\n", len);
    } else {
        printf("R refused 0\n");             /* kum-send-refuse */
    }
}
static void op_poll(int bound, int queued, int closed){
    if (!bound) { printf("R invalid 0\n"); return; } /* kum-bound */
    int st = 0;
    if (queued > 0) st |= 0x01;              /* kum-status-in */
    if (closed) st |= 0x04;                  /* kum-status-hup */
    printf("R %d %d\n", queued > 0 ? 1 : 0, st);     /* kum-poll-ready */
}
int main(void){
    static char linebuf[4096];
    while (fgets(linebuf, sizeof linebuf, stdin)) {
        char op[8]={0};
        if (sscanf(linebuf, "%7s", op) != 1) continue;
        if (!strcmp(op,"R")) {
            int a=0,b=0; sscanf(linebuf, "%*s %d %d", &a,&b); op_recv(a,b);
        } else if (!strcmp(op,"S")) {
            int a=0,b=0; sscanf(linebuf, "%*s %d %d", &a,&b); op_send(a,b);
        } else if (!strcmp(op,"P")) {
            int a=0,b=0,c=0; sscanf(linebuf, "%*s %d %d %d", &a,&b,&c); op_poll(a,b,c);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: KumMut) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-kum-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut src = DRIVER_C.to_string();
    match mode {
        KumMut::Clean => {}
        KumMut::RecvAccept256 => src = patch(&src, "    if (len <= 255 && len <= cap) {          /* kum-recv-accept */",
            "    if (len <= 4096 && len <= cap) { /* A2-1327 mutation */", "RecvAccept256")?,
        KumMut::RecvTruncate => src = patch(&src, "    if (len <= 255 && len <= cap) {          /* kum-recv-accept */",
            "    if (len > cap && len <= 255) { printf(\"R ok %d 0\\n\", cap); return; } if (len <= 255 && len <= cap) { /* A2-1327 mutation */", "RecvTruncate")?,
        KumMut::SendAcceptOver255 => src = patch(&src, "    if (len <= 255 && len <= room) {         /* kum-send-accept */",
            "    if (len <= room) { /* A2-1327 mutation */", "SendAcceptOver255")?,
        KumMut::SendPartialOnRefuse => src = patch(&src, "        printf(\"R refused 0\\n\");             /* kum-send-refuse */",
            "        printf(\"R ok %d\\n\", len <= 255 && room > 0 ? room : 0); /* A2-1327 mutation */", "SendPartialOnRefuse")?,
        KumMut::ZeroLenRefused => src = patch(&src, "        if (len == 0) { /* kum-zero-slot */ }",
            "        if (len == 0) { printf(\"R refused 0 1\\n\"); return; } /* A2-1327 mutation */", "ZeroLenRefused")?,
        KumMut::PollEmptyReady => src = patch(&src, "    printf(\"R %d %d\\n\", queued > 0 ? 1 : 0, st);     /* kum-poll-ready */",
            "    printf(\"R %d %d\\n\", 1, st); /* A2-1327 mutation */", "PollEmptyReady")?,
        KumMut::UnboundAccepted => src = patch(&src, "    if (!bound) { printf(\"R invalid 0\\n\"); return; } /* kum-bound */",
            "    if (0) { printf(\"R invalid 0\\n\"); return; } /* A2-1327 mutation */", "UnboundAccepted")?,
        KumMut::StatusInClear => src = patch(&src, "    if (queued > 0) st |= 0x01;              /* kum-status-in */",
            "    /* A2-1327 mutation: IN bit never set */", "StatusInClear")?,
        KumMut::HupDropped => src = patch(&src, "    if (closed) st |= 0x04;                  /* kum-status-hup */",
            "    /* A2-1327 mutation: HUP bit dropped */", "HupDropped")?,
        KumMut::RecvConsumesOnRefuse => src = patch(&src, "        printf(\"R refused 0 1\\n\");          /* kum-refuse-pending */",
            "        printf(\"R refused 0 0\\n\"); /* A2-1327 mutation */", "RecvConsumesOnRefuse")?,
    }
    std::fs::write(dir.join("driver.c"), &src).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("kum_driver");
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc ksock_udp_mailbox ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: KumMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models (from the a2-1321 spec) ----

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

/// (len, cap) per kind-0 receive variant.
pub const RECV_VARIANTS: [(u16, u16); 8] = [
    (0, 255),
    (1, 255),
    (255, 255),
    (256, 255),
    (100, 50),
    (255, 254),
    (256, 300),
    (10, 10),
];

fn recv_model(v: &(u16, u16)) -> String {
    let (len, cap) = *v;
    if len <= 255 && len <= cap {
        format!("R ok {len} 0")
    } else {
        "R refused 0 1".into()
    }
}

/// (len, room) per kind-1 send variant.
pub const SEND_VARIANTS: [(u16, u16); 8] = [
    (0, 255),
    (255, 255),
    (256, 255),
    (100, 50),
    (2048, 2048),
    (255, 0),
    (1, 0),
    (254, 255),
];

fn send_model(v: &(u16, u16)) -> String {
    let (len, room) = *v;
    if len <= 255 && len <= room {
        format!("R ok {len}")
    } else {
        "R refused 0".into()
    }
}

/// (bound, queued, closed) per kind-2 poll variant.
pub const POLL_VARIANTS: [(u8, u16, u8); 8] = [
    (1, 1, 0),
    (1, 0, 0),
    (0, 0, 0),
    (1, 0, 1),
    (1, 5, 1),
    (0, 1, 0),
    (1, 2, 0),
    (0, 0, 1),
];

fn poll_model(v: &(u8, u16, u8)) -> String {
    let (bound, queued, closed) = *v;
    if bound == 0 {
        return "R invalid 0".into();
    }
    let mut st = 0u16;
    if queued > 0 {
        st |= 0x01;
    }
    if closed == 1 {
        st |= 0x04;
    }
    format!("R {} {st}", u8::from(queued > 0))
}

fn tok(s: &str, i: usize) -> &str {
    s.split_whitespace().nth(i).unwrap_or("")
}

fn signature_for(inp: &KumInput, expected: &str, actual: &str) -> &'static str {
    match inp.kind {
        0 => {
            let moved: u16 = tok(actual, 2).parse().unwrap_or(0);
            if tok(actual, 1) == "ok" && moved > 255 {
                "kum:recv-ceiling"
            } else if tok(expected, 1) == "refused" && tok(actual, 1) == "ok" {
                "kum:recv-truncate"
            } else if tok(expected, 1) == "refused" && tok(actual, 3) == "0" {
                "kum:refuse-pending"
            } else if inp.a == 0 {
                "kum:zero-len"
            } else {
                "kum:recv-ceiling"
            }
        }
        1 => {
            let moved: u16 = tok(actual, 2).parse().unwrap_or(0);
            if moved > 255 {
                "kum:send-ceiling"
            } else {
                "kum:send-refuse"
            }
        }
        _ => {
            if tok(expected, 1) == "invalid" {
                "kum:unbound"
            } else if tok(actual, 1) != tok(expected, 1) {
                "kum:poll-empty"
            } else if matches!(inp.a, 3 | 4) {
                "kum:hup"
            } else {
                "kum:status-in"
            }
        }
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct KumRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &KumCase, mode: KumMut) -> Result<KumRun, String> {
    if !pins_ok() {
        return Ok(KumRun { passed: false, failure_signature: Some("kum:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                let v = RECV_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("R {} {}\n", v.0, v.1));
                expected.push(recv_model(&v));
            }
            1 => {
                let v = SEND_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("S {} {}\n", v.0, v.1));
                expected.push(send_model(&v));
            }
            _ => {
                let v = POLL_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("P {} {} {}\n", v.0, v.1, v.2));
                expected.push(poll_model(&v));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-kum-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(KumRun { passed: false, failure_signature: Some("kum:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_KUM_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("KUM MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp, e, a).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("kum:poll-empty".into());
    }
    Ok(KumRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_kum(case: &KumCase, mode: KumMut) -> Result<KumRun, String> {
    run_case(case, mode)
}

pub fn run_kum_clean(case: &KumCase, _mutate: bool) -> Result<KumRun, String> {
    run_case(case, KumMut::Clean)
}

pub fn kum_witness_case() -> KumCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 4, 0, 0, 0),
        (0, 3, 0, 0, 0),
        (1, 2, 0, 0, 0),
        (1, 3, 0, 0, 0),
        (0, 0, 0, 0, 0),
        (2, 1, 0, 0, 0),
        (2, 2, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 3, 0, 0, 0),
        (0, 6, 0, 0, 0),
        (1, 4, 0, 0, 0),
        (2, 4, 0, 0, 0),
    ];
    KumCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| KumInput { kind, a, b, c, d }).collect(),
    }
}

pub const KUM_MAX: usize = KUM_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = kum_witness_case();
        assert!(case.in_support());
        let r = run_kum(&case, KumMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = kum_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in KUM_MUTATIONS {
            let r = run_kum(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 6, "distinct signatures: {sigs:?}");
    }
}

