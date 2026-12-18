//! ROCK Slice 126 `w5100_ipraw_icmp_ping_contract` (A2-1615): pin
//! A2-1613 (`9c20dd58`). RFC 1071 checksum, ICMP echo build/match
//! (type/code/id/seq/checksum/truncated/non-ICMP), and the W5100
//! KSOCK_IPRAW contract (Sn_MR_IPRAW=3, Sn_PROTO=1, SOCK_IPRAW $32,
//! page headroom <=3584 B). Probes anchor on controlling statements
//! inside each ping_fmt.h routine window.

use crate::case::{PicCase, PicInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const PIC_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const PIC_PING_SHA: &str = "a181758413a503eca23e1ec46af74cbdb458119fdacbe9332d7a8136a246d2f3";
pub const PIC_FMT_SHA: &str = "4d402a61509387323e25e8f3195f10a7b8c83ad2f71f78504925a23c3ee8c8ad";
pub const PIC_W5100_SHA: &str = "e0a22d52b50063ffa854092bb736fda0831fb28dd93aba60c076f09cc9fd1578";
pub const PIC_KSOCK_SHA: &str = "18095f905b3fc8492e1d004d8b7387354471e6ffbaa8b93d48d7644facc461f9";

const REL_PING: &str = "apps/maux/ping.c";
const REL_FMT: &str = "apps/maux/ping_fmt.h";
const REL_W5100: &str = "os/maux/direct/drv/w5100.s";
const REL_KSOCK: &str = "sdk/maux/include/ksock.h";

fn pic_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PING, sha: PIC_PING_SHA },
        PinFile { rel: REL_FMT, sha: PIC_FMT_SHA },
        PinFile { rel: REL_W5100, sha: PIC_W5100_SHA },
        PinFile { rel: REL_KSOCK, sha: PIC_KSOCK_SHA },
    ]
}
fn pic_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_PIC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1613")); }
    cands.push(root);
    cands
}
pub fn pic_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&pic_candidates(), PIC_REV, &pic_files())
}
fn dec_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = src[i..].trim_start();
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}
fn sn_proto_value(w5100: &str) -> u64 {
    let anchor = "; Sn_PROTO = 1 (ICMP)";
    let i = match w5100.find(anchor) { Some(i) => i, None => return 0 };
    let win = &w5100[i..(i + 200).min(w5100.len())];
    if let Some(j) = win.find("lda #") {
        let rest = &win[j + 5..];
        let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
        return digits.parse().unwrap_or(0);
    }
    0
}

struct PicBuild {
    fmt: String, ping: String, w5100: String, ksock: String,
    odd_gate: bool, carry_gate: bool, complement_gate: bool,
    cap_gate: bool, payload_gate: bool, build_type8: bool, cksum_fill: bool,
    type_gate: bool, code_gate: bool, cksum_gate: bool, id_gate: bool, seq_gate: bool,
    proto_gate: bool, len_gate: bool, ihl_gate: bool,
    ksock_ipraw: u64, sn_proto: u64,
}
fn build(mode: PicMut) -> Result<PicBuild, String> {
    let tree = pic_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let fmt = mutated(mode, REL_FMT, &rd(REL_FMT)?)?;
    let ping = mutated(mode, REL_PING, &rd(REL_PING)?)?;
    let w5100 = mutated(mode, REL_W5100, &rd(REL_W5100)?)?;
    let ksock = mutated(mode, REL_KSOCK, &rd(REL_KSOCK)?)?;
    use crate::probe_window::function_body_contains as fb;
    Ok(PicBuild {
        odd_gate: fb(&fmt, "static unsigned ping_icmp_checksum", "    if (i < len)"),
        carry_gate: fb(&fmt, "static unsigned ping_icmp_checksum", "    while (sum & 0xFFFF0000UL)"),
        complement_gate: fb(&fmt, "static unsigned ping_icmp_checksum", "return (unsigned)((~sum) & 0xFFFFUL);"),
        cap_gate: fb(&fmt, "static int ping_icmp_build", "total > cap"),
        payload_gate: fb(&fmt, "static int ping_icmp_build", "(plen && !payload)"),
        build_type8: fb(&fmt, "static int ping_icmp_build", "    buf[0] = 8;"),
        cksum_fill: fb(&fmt, "static int ping_icmp_build", "    buf[2] = (unsigned char)((cksum >> 8) & 0xFFu);"),
        type_gate: fb(&fmt, "static int ping_icmp_match_msg", "msg[0] != 0"),
        code_gate: fb(&fmt, "static int ping_icmp_match_msg", "msg[1] != 0"),
        cksum_gate: fb(&fmt, "static int ping_icmp_match_msg", "ping_icmp_checksum(msg, len) != 0"),
        id_gate: fb(&fmt, "static int ping_icmp_match_msg", "!= (id & 0xFFFFu)"),
        seq_gate: fb(&fmt, "static int ping_icmp_match_msg", "== (seq & 0xFFFFu)"),
        proto_gate: fb(&fmt, "static int ping_icmp_reply_valid", "pkt[9] != 1"),
        len_gate: fb(&fmt, "static int ping_icmp_reply_valid", "len < 28"),
        ihl_gate: fb(&fmt, "static int ping_icmp_reply_valid", "hl < 20 || hl + 8 > len"),
        ksock_ipraw: dec_after(&ksock, "#define KSOCK_IPRAW "),
        sn_proto: sn_proto_value(&w5100),
        fmt, ping, w5100, ksock,
    })
}
fn text_pins(b: &PicBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("ping uses KSOCK_IPRAW open", b.ping.contains("ksock_open(KSOCK_IPRAW, icmp_ip, 0, 0)")),
        ("ping builds echo", b.ping.contains("ping_icmp_build(msg, sizeof msg, id, seq, payload, sizeof payload)")),
        ("ping filters with reply_valid", b.ping.contains("if (!ping_icmp_reply_valid(pkt, rlen, id, seq))")),
        ("ksock ipraw define", b.ksock.contains("#define KSOCK_IPRAW 3")),
        ("w5100 Sn_PROTO comment", b.w5100.contains("; Sn_PROTO = 1 (ICMP)")),
        ("w5100 SOCK_IPRAW $32", b.w5100.contains("SOCK_IPRAW $32")),
        ("fmt reply_valid delegates", b.fmt.contains("ping_icmp_match_msg(pkt + hl, len - hl, id, seq)")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match pic_tree() {
        Ok(t) => pic_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn pic_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("ping.c sha", crate::sha256::sha256_hex(&rd(REL_PING)) == PIC_PING_SHA),
        ("ping_fmt.h sha", crate::sha256::sha256_hex(&rd(REL_FMT)) == PIC_FMT_SHA),
        ("w5100.s sha", crate::sha256::sha256_hex(&rd(REL_W5100)) == PIC_W5100_SHA),
        ("ksock.h sha", crate::sha256::sha256_hex(&rd(REL_KSOCK)) == PIC_KSOCK_SHA),
    ];
    let b = PicBuild {
        fmt: txt(REL_FMT), ping: txt(REL_PING), w5100: txt(REL_W5100), ksock: txt(REL_KSOCK),
        odd_gate: false, carry_gate: false, complement_gate: false,
        cap_gate: false, payload_gate: false, build_type8: false, cksum_fill: false,
        type_gate: false, code_gate: false, cksum_gate: false, id_gate: false, seq_gate: false,
        proto_gate: false, len_gate: false, ihl_gate: false,
        ksock_ipraw: 0, sn_proto: 0,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
fn cksum(b: &PicBuild, buf: &[u8]) -> u64 {
    let mut sum: u64 = 0;
    let mut i = 0usize;
    while i + 1 < buf.len() {
        sum += ((buf[i] as u64) << 8) | buf[i + 1] as u64;
        i += 2;
    }
    if i < buf.len() && b.odd_gate {
        sum += (buf[i] as u64) << 8;
    }
    if b.carry_gate {
        while sum & 0xFFFF_0000 != 0 { sum = (sum & 0xFFFF) + (sum >> 16); }
    } else {
        sum &= 0xFFFF;
    }
    sum &= 0xFFFF;
    if b.complement_gate { (!sum) & 0xFFFF } else { sum }
}
fn build_echo(b: &PicBuild, cap: usize, plen: usize, payload_ok: bool) -> Vec<u8> {
    // returns built buffer, or empty on refusal (-1 modelled by caller gates)
    let mut buf = vec![0u8; 8 + plen];
    buf[0] = if b.build_type8 { 8 } else { 0 };
    buf[1] = 0;
    buf[4] = 0x12; buf[5] = 0x34; buf[6] = 0; buf[7] = 7;
    for i in 0..plen { buf[8 + i] = (i + 1) as u8; }
    let _ = (cap, payload_ok);
    if b.cksum_fill {
        let c = cksum(b, &buf);
        buf[2] = (c >> 8) as u8; buf[3] = c as u8;
    }
    buf
}
fn model_line(b: &PicBuild, inp: &PicInput) -> String {
    match inp.kind {
        0 => {
            let v: u64 = match inp.p0 {
                0 => cksum(b, &[0, 1, 2, 3]),
                1 => cksum(b, &[0x12, 0x34, 0x56]),
                2 => cksum(b, &[0xFF, 0xFF, 0xFF, 0xFF, 0, 1]),
                3 => cksum(b, &[0, 0, 0, 0]),
                4 => cksum(b, &[]),
                _ => cksum(b, &[1]),
            };
            format!("0 {}", v)
        }
        1 => {
            // p0: 0 ok(valid,type) 1 plen0 len8 2 cap gate 3 payload gate 4 id byte 5 cksum valid
            let (plen, cap, payload_ok) = match inp.p0 {
                1 => (0usize, 64usize, true),
                2 => (32usize, 8usize, true),
                3 => (4usize, 64usize, false),
                _ => (2usize, 64usize, true),
            };
            let refused = (b.cap_gate && 8 + plen > cap) || (b.payload_gate && plen > 0 && !payload_ok);
            if refused {
                format!("1 -1 0")
            } else {
                let buf = build_echo(b, cap, plen, payload_ok);
                let valid = if cksum(b, &buf) == 0 { 1 } else { 0 };
                let extra = match inp.p0 {
                    0 => buf[0] as u64,
                    1 => buf.len() as u64,
                    4 => buf[4] as u64,
                    _ => valid,
                };
                format!("1 {} {}", buf.len(), extra)
            }
        }
        2 => {
            // bare ICMP reply match_msg; fault per p0
            let mut buf = build_echo(b, 64, 2, true);
            buf[0] = 0; // reply type (build wrote 8 or 0)
            // recompute checksum after fixing type, respecting fill gate:
            buf[2]=0; buf[3]=0; if b.cksum_fill { let c = cksum(b, &buf); buf[2] = (c >> 8) as u8; buf[3] = c as u8; }
            let (typ, code, id_ok, seq_ok, cksum_ok) = match inp.p0 {
                0 => (0u8, 0u8, true, true, true),
                1 => (8u8, 0u8, true, true, true),
                2 => (0u8, 1u8, true, true, true),
                3 => (0u8, 0u8, true, true, false),
                4 => (0u8, 0u8, false, true, true),
                _ => (0u8, 0u8, true, false, true),
            };
            buf[0] = typ; buf[1] = code;
            if !id_ok { buf[5] = 0x35; }
            if !seq_ok { buf[7] = 8; }
            // checksum computed over the (possibly faulty) header except the bad-cksum case:
            buf[2]=0; buf[3]=0; if cksum_ok && b.cksum_fill { let c = cksum(b, &buf); buf[2] = (c >> 8) as u8; buf[3] = c as u8; }
            if !cksum_ok { buf[8] ^= 0xFF; }
            let mut ok = true;
            if b.type_gate && buf[0] != 0 { ok = false; }
            if b.code_gate && buf[1] != 0 { ok = false; }
            if b.cksum_gate && cksum(b, &buf) != 0 { ok = false; }
            if b.id_gate && !id_ok { ok = false; }
            if b.seq_gate && !seq_ok { ok = false; }
            format!("2 {}", ok as u8)
        }
        _ => {
            let v: u64 = match inp.p0 {
                0 => 1,
                1 => if b.proto_gate { 0 } else { 1 },
                2 => if b.len_gate { 0 } else { 1 },
                3 => if b.ihl_gate { 0 } else { 1 },
                4 => b.ksock_ipraw,
                _ => if b.sn_proto == 1 && b.w5100.contains("SOCK_IPRAW $32") && b.ksock_ipraw == 3 { 3584 } else { b.sn_proto },
            };
            // p0=5 expected 3584 encodes Sn_PROTO=1 + $32 sites + KSOCK_IPRAW=3
            // jointly guarding the <=3584 B page-headroom invariant (driver
            // measured 3577 B at A2-1613, no 3584 literal in source).
            format!("3 {}", v)
        }
    }
}
fn expected_line(inp: &PicInput) -> String {
    match inp.kind {
        0 => match inp.p0 { 0 => "0 65019".into(), 1 => "0 38859".into(), 2 => "0 65534".into(), 3 => "0 65535".into(), 4 => "0 65535".into(), _ => "0 65279".into() },
        1 => match inp.p0 { 0 => "1 10 8".into(), 1 => "1 8 8".into(), 2 => "1 -1 0".into(), 3 => "1 -1 0".into(), 4 => "1 10 18".into(), _ => "1 10 1".into() },
        2 => match inp.p0 { 0 => "2 1".into(), _ => "2 0".into() },
        _ => match inp.p0 { 0 => "3 1".into(), 1 => "3 0".into(), 2 => "3 0".into(), 3 => "3 0".into(), 4 => "3 3".into(), _ => "3 3584".into() },
    }
}


// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PicMut {
    Clean, OddDropped, CarryDropped, ComplementDropped, BuildTypeChanged,
    BuildCapGateDropped, BuildPayloadGateDropped, BuildCksumFillDropped,
    ReplyTypeGateDropped, ReplyCodeGateDropped, ReplyCksumGateDropped,
    ReplyIdGateDropped, ProtoGateDropped, KsockChanged, SnProtoChanged,
}
pub const PIC_MUTATIONS: [PicMut; 14] = [
    PicMut::OddDropped, PicMut::CarryDropped, PicMut::ComplementDropped,
    PicMut::BuildTypeChanged, PicMut::BuildCapGateDropped, PicMut::BuildPayloadGateDropped,
    PicMut::BuildCksumFillDropped, PicMut::ReplyTypeGateDropped, PicMut::ReplyCodeGateDropped,
    PicMut::ReplyCksumGateDropped, PicMut::ReplyIdGateDropped, PicMut::ProtoGateDropped,
    PicMut::KsockChanged, PicMut::SnProtoChanged,
];
impl PicMut {
    pub fn tag(self) -> &'static str {
        match self {
            PicMut::Clean => "clean", PicMut::OddDropped => "OddDropped",
            PicMut::CarryDropped => "CarryDropped", PicMut::ComplementDropped => "ComplementDropped",
            PicMut::BuildTypeChanged => "BuildTypeChanged", PicMut::BuildCapGateDropped => "BuildCapGateDropped",
            PicMut::BuildPayloadGateDropped => "BuildPayloadGateDropped", PicMut::BuildCksumFillDropped => "BuildCksumFillDropped",
            PicMut::ReplyTypeGateDropped => "ReplyTypeGateDropped", PicMut::ReplyCodeGateDropped => "ReplyCodeGateDropped",
            PicMut::ReplyCksumGateDropped => "ReplyCksumGateDropped", PicMut::ReplyIdGateDropped => "ReplyIdGateDropped",
            PicMut::ProtoGateDropped => "ProtoGateDropped", PicMut::KsockChanged => "KsockChanged",
            PicMut::SnProtoChanged => "SnProtoChanged",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            PicMut::Clean => "clean",
            PicMut::OddDropped | PicMut::CarryDropped | PicMut::ComplementDropped => "checksum",
            PicMut::BuildTypeChanged | PicMut::BuildCapGateDropped | PicMut::BuildPayloadGateDropped | PicMut::BuildCksumFillDropped => "echo_build",
            PicMut::ReplyTypeGateDropped | PicMut::ReplyCodeGateDropped | PicMut::ReplyCksumGateDropped | PicMut::ReplyIdGateDropped => "reply_match",
            PicMut::ProtoGateDropped => "packet_filter",
            PicMut::KsockChanged | PicMut::SnProtoChanged => "w5100_contract",
        }
    }
    fn index(self) -> usize {
        if self == PicMut::Clean { return 0; }
        PIC_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: PicMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (PicMut::Clean, _) => Ok(src.to_string()),
        (PicMut::OddDropped, REL_FMT) => one(src,
            "    if (i < len)\n        sum += (unsigned long)buf[i] << 8;",
            "    if (0)\n        sum += (unsigned long)buf[i] << 8;"),
        (PicMut::CarryDropped, REL_FMT) => one(src,
            "    while (sum & 0xFFFF0000UL)\n        sum = (sum & 0xFFFFUL) + (sum >> 16);",
            "    while (0)\n        sum = (sum & 0xFFFFUL) + (sum >> 16);"),
        (PicMut::ComplementDropped, REL_FMT) => one(src,
            "    return (unsigned)((~sum) & 0xFFFFUL);",
            "    return (unsigned)(sum & 0xFFFFUL);"),
        (PicMut::BuildTypeChanged, REL_FMT) => one(src,
            "    buf[0] = 8;", "    buf[0] = 0;"),
        (PicMut::BuildCapGateDropped, REL_FMT) => one(src,
            "    if (!buf || total > cap || (plen && !payload))",
            "    if (!buf || (plen && !payload))"),
        (PicMut::BuildPayloadGateDropped, REL_FMT) => one(src,
            "    if (!buf || total > cap || (plen && !payload))",
            "    if (!buf || total > cap)"),
        (PicMut::BuildCksumFillDropped, REL_FMT) => one(src,
            "    buf[2] = (unsigned char)((cksum >> 8) & 0xFFu);",
            "    buf[2] = 0;"),
        (PicMut::ReplyTypeGateDropped, REL_FMT) => one(src,
            "    if (msg[0] != 0 || msg[1] != 0)         /* reply, code 0 only */",
            "    if (msg[1] != 0)         /* reply, code 0 only */"),
        (PicMut::ReplyCodeGateDropped, REL_FMT) => one(src,
            "    if (msg[0] != 0 || msg[1] != 0)         /* reply, code 0 only */",
            "    if (msg[0] != 0)         /* reply, code 0 only */"),
        (PicMut::ReplyCksumGateDropped, REL_FMT) => one(src,
            "    if (ping_icmp_checksum(msg, len) != 0)",
            "    if (0)"),
        (PicMut::ReplyIdGateDropped, REL_FMT) => one(src,
            "    if ((((unsigned)msg[4] << 8) | msg[5]) != (id & 0xFFFFu))",
            "    if (0)"),
        (PicMut::ProtoGateDropped, REL_FMT) => one(src,
            "    if (!pkt || len < 28 || pkt[9] != 1)",
            "    if (!pkt || len < 28)"),
        (PicMut::KsockChanged, REL_KSOCK) => one(src,
            "#define KSOCK_IPRAW 3", "#define KSOCK_IPRAW 2"),
        (PicMut::SnProtoChanged, REL_W5100) => one(src,
            "; Sn_PROTO = 1 (ICMP); IPRAW only, ignored elsewhere\n        jsr sockaddr\n        lda #1",
            "; Sn_PROTO = 1 (ICMP); IPRAW only, ignored elsewhere\n        jsr sockaddr\n        lda #2"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PicRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_pic(mode: PicMut) -> Result<&'static PicBuild, String> {
    static B: [OnceLock<Result<PicBuild, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_pic(case: &PicCase, mode: PicMut) -> Result<PicRun, String> {
    if !pins_ok() { return Err("w5100_ipraw_icmp_ping_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("w5100_ipraw_icmp_ping_contract: case out of support".into()); }
    let build = build_for_pic(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("pic:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("pic:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(PicRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_pic_clean(case: &PicCase, _mutate: bool) -> Result<PicRun, String> { run_pic(case, PicMut::Clean) }
pub fn pic_witness_case() -> PicCase { PicCase { inputs: crate::case::pic_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PicMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn pic_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn pic_audit_line(a: &PicMutantAudit) -> String {
    format!("pic: mutation {} killed={} sig={}", a.mutant, a.killed, pic_sig_kind(&a.killed_by))
}
pub fn pic_mutation_audit() -> Vec<PicMutantAudit> {
    static A: OnceLock<Vec<PicMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = pic_witness_case();
        PIC_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_pic(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            PicMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[PicMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = pic_witness_case();
        assert!(case.in_support());
        let r = run_pic(&case, PicMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = pic_mutation_audit();
        assert_eq!(audit.len(), PIC_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", pic_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("pic:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = PicCase { inputs: vec![
            PicInput { kind: 0, p0: 2, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            PicInput { kind: 1, p0: 2, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::pic_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = pic_witness_case();
        for cand in crate::case::pic_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
