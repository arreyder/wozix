//! Socket/SSC/net slice driver (A2-1096, ROCK-P2d `#8`): SLIP/PPP
//! framing + byte-stuffing + CRC/FCS + fragmented/corrupted frame
//! recovery against production `os/maux/netd/slip_crc.c` (host-gcc
//! build, temp-dir), checked against an independent Rust port of the
//! encoder and the `slip_rx_byte` receiver state machine.
//!
//! The guest harness has two modes: `enc` (one `E <type> <hexbody>`
//! line per frame spec → `ENC <ret> <hexout>`) and `rx` (raw wire
//! bytes on stdin → `EV <rc> <type> <plen> <hexpayload>` per completed
//! or rejected frame, then `STATS` counters).

use crate::bank1::run_tool;
use crate::case::{NetCase, Seg};
use crate::diff::ccitt_false;
use crate::driver::root;
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::io::Write as _;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;
use std::time::{Duration, Instant};

pub const SLIP_FLAG: u8 = 0x7E;
pub const SLIP_ESC: u8 = 0x7D;
pub const SLIP_MAX_FRAME: usize = 576;
pub const SLIP_HDR: usize = 3;

fn needs_esc(b: u8) -> bool {
    matches!(b, 0x7E | 0x7D | 0x11 | 0x13 | 0x16)
}

/// Rust reference encoder (port of `slip_encode`).
/// Returns None when the production encoder would return -1.
pub fn slip_encode_model(ty: u8, body: &[u8]) -> Option<Vec<u8>> {
    if body.len() + SLIP_HDR > SLIP_MAX_FRAME {
        return None;
    }
    let mut raw = Vec::with_capacity(body.len() + SLIP_HDR);
    raw.push(ty);
    raw.extend_from_slice(body);
    let crc = ccitt_false(&raw);
    raw.push((crc >> 8) as u8);
    raw.push(crc as u8);
    let mut out = vec![SLIP_FLAG];
    for &b in &raw {
        if needs_esc(b) {
            out.push(SLIP_ESC);
            out.push(b ^ 0x20);
        } else {
            out.push(b);
        }
    }
    out.push(SLIP_FLAG);
    Some(out)
}

/// Rust reference receiver: exact port of `slip_rx_byte` semantics.
#[derive(Default, Clone, Debug)]
pub struct RxModel {
    buf: Vec<u8>,
    esc: bool,
    overflow: bool,
    pub frames: u64,
    pub crc_errors: u64,
    pub oversize: u64,
    pub resyncs: u64,
}

impl RxModel {
    /// Feed one byte; returns (rc, Option<(type, payload)>).
    pub fn byte(&mut self, b: u8) -> (i32, Option<(u8, Vec<u8>)>) {
        if b == SLIP_FLAG {
            let mut rc = 0;
            let mut done = None;
            if self.overflow {
                self.oversize += 1;
                self.resyncs += 1;
                rc = -1;
            } else if self.buf.len() >= SLIP_HDR {
                let n = self.buf.len();
                let want = ((self.buf[n - 2] as u16) << 8) | self.buf[n - 1] as u16;
                if ccitt_false(&self.buf[..n - 2]) == want {
                    self.frames += 1;
                    rc = 1;
                    done = Some((self.buf[0], self.buf[1..n - 2].to_vec()));
                } else {
                    self.crc_errors += 1;
                    rc = -1;
                }
            } else if !self.buf.is_empty() {
                self.resyncs += 1;
                rc = -1;
            }
            self.buf.clear();
            self.esc = false;
            self.overflow = false;
            return (rc, done);
        }
        if self.esc {
            self.esc = false;
            let b = b ^ 0x20;
            if self.buf.len() < SLIP_MAX_FRAME {
                self.buf.push(b);
            } else {
                self.overflow = true;
            }
            return (0, None);
        }
        if b == SLIP_ESC {
            self.esc = true;
            return (0, None);
        }
        if self.overflow {
            return (0, None);
        }
        if self.buf.len() < SLIP_MAX_FRAME {
            self.buf.push(b);
        } else {
            self.overflow = true;
        }
        (0, None)
    }
    pub fn feed(&mut self, wire: &[u8]) -> Vec<(i32, Option<(u8, Vec<u8>)>)> {
        let mut evs = Vec::new();
        for &b in wire {
            let (rc, done) = self.byte(b);
            if rc != 0 {
                evs.push((rc, done));
            }
        }
        evs
    }
}

/// Build the wire stream for a case from seg specs.
pub fn seg_wire(seg: &Seg) -> Vec<u8> {
    match seg {
        Seg::Frame { ty, body } => slip_encode_model(*ty, body).unwrap_or_default(),
        Seg::Corrupt { ty, body, flip_at, xor } => {
            let mut w = slip_encode_model(*ty, body).unwrap_or_default();
            if !w.is_empty() {
                let i = (*flip_at).min(w.len() - 1);
                w[i] ^= xor;
            }
            w
        }
        Seg::Truncated { ty, body, keep } => {
            let w = slip_encode_model(*ty, body).unwrap_or_default();
            w[..(*keep).min(w.len())].to_vec()
        }
        Seg::Raw(b) => b.clone(),
        Seg::Oversize => {
            let mut w = vec![SLIP_FLAG];
            w.extend(std::iter::repeat(0x41).take(600));
            w.push(SLIP_FLAG);
            w
        }
    }
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct NetChecks {
    pub encode_ok: bool,
    pub rx_events_ok: bool,
    pub counters_ok: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct NetResult {
    pub checks: NetChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub wire_len: usize,
    pub frames: u64,
    pub crc_errors: u64,
    pub oversize: u64,
    pub resyncs: u64,
}

const HARNESS_C: &str = r#"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "slip_crc.h"
static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
int main(int argc, char **argv)
{
    static slip_rx rx;
    static unsigned char out[2 * SLIP_MAX_FRAME + 8];
    static unsigned char body[4096];
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "enc")) {
        char line[16384];
        while (fgets(line, sizeof line, stdin)) {
            unsigned ty; char hx[16384];
            hx[0] = 0;
            if (sscanf(line + 1, "%u %16383s", &ty, hx) < 1) continue;
            int n = 0;
            if (strcmp(hx, "-") && hx[0]) {
                size_t hl = strlen(hx);
                for (size_t i = 0; i + 1 < hl && n < (int)sizeof body; i += 2)
                    body[n++] = (unsigned char)(hexval(hx[i]) * 16 + hexval(hx[i+1]));
            }
            int r = slip_encode((unsigned char)ty, body, n, out, (int)sizeof out);
            if (r < 0) { printf("ENC -1 -\n"); }
            else {
                printf("ENC %d ", r);
                for (int i = 0; i < r; i++) printf("%02x", out[i]);
                printf("\n");
            }
            fflush(stdout);
        }
        return 0;
    }
    if (!strcmp(argv[1], "rx")) {
        slip_rx_init(&rx);
        int c;
        while ((c = getchar()) != EOF) {
            int rc = slip_rx_byte(&rx, (unsigned char)c);
            if (rc != 0) {
                if (rc == 1) {
                    printf("EV 1 %u %d ", rx.type, rx.plen);
                    const unsigned char *p = slip_rx_payload(&rx);
                    if (rx.plen == 0) printf("-");
                    for (int i = 0; i < rx.plen; i++) printf("%02x", p[i]);
                    printf("\n");
                } else {
                    printf("EV -1 0 0 -\n");
                }
                fflush(stdout);
            }
        }
        printf("STATS %lu %lu %lu %lu\n", rx.frames, rx.crc_errors, rx.oversize, rx.resyncs);
        return 0;
    }
    return 2;
}
"#;

struct NetBuild {
    enc: PathBuf,
    enc_mut: PathBuf,
    rx: PathBuf,
}

fn gcc_bin() -> String {
    std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string())
}

fn net_build() -> Result<&'static NetBuild, String> {
    static CACHE: OnceLock<Result<NetBuild, String>> = OnceLock::new();
    CACHE
        .get_or_init(|| {
            let r = root();
            let netd = r.join("os/maux/netd");
            for f in ["slip_crc.c", "slip_crc.h"] {
                if !netd.join(f).exists() {
                    return Err(format!("missing production source {}", netd.join(f).display()));
                }
            }
            let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-net-{}", std::process::id())));
            std::fs::create_dir_all(&dir).map_err(|e| format!("net build dir: {e}"))?;
            let src = dir.join("harness.c");
            std::fs::write(&src, HARNESS_C).map_err(|e| format!("write harness: {e}"))?;
            let build = |slip_c: &Path, out_name: &str| -> Result<PathBuf, String> {
                let exe = dir.join(out_name);
                run_tool(
                    Command::new(gcc_bin())
                        .current_dir(&dir)
                        .args(["-std=c99", "-Wall", "-Wextra", "-O2"])
                        .arg(format!("-I{}", netd.display()))
                        .arg(&src)
                        .arg(slip_c)
                        .arg("-o")
                        .arg(&exe),
                    &format!("gcc net build {out_name}"),
                )?;
                Ok(exe)
            };
            let enc = build(&netd.join("slip_crc.c"), "harness")?;
            // Mutated encoder: SLIP_CREDIT ($16) never escaped.
            let slip_src = std::fs::read_to_string(netd.join("slip_crc.c"))
                .map_err(|e| format!("read slip_crc.c: {e}"))?;
            const SITE: &str = "|| b == SLIP_CREDIT";
            if slip_src.matches(SITE).count() != 1 {
                return Err(format!(
                    "mutation site {SITE:?} occurs {} times, want exactly 1",
                    slip_src.matches(SITE).count()
                ));
            }
            let mut_src = slip_src.replace(SITE, "|| b == SLIP_FLAG");
            let mut_c = dir.join("slip_crc_mut.c");
            std::fs::write(&mut_c, &mut_src).map_err(|e| format!("write mutated slip_crc.c: {e}"))?;
            let enc_mut = build(&mut_c, "harness-mut")?;
            Ok(NetBuild { enc: enc.clone(), enc_mut, rx: enc })
        })
        .as_ref()
        .map_err(|e| e.clone())
}

fn run_guest(exe: &Path, mode: &str, input: &[u8], tag: &str) -> Result<String, String> {
    use std::io::Read as _;
    let mut child = Command::new(exe)
        .arg(mode)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn {tag}: {e}"))?;
    if let Some(mut si) = child.stdin.take() {
        let data = input.to_vec();
        std::thread::spawn(move || {
            let _ = si.write_all(&data);
        });
    }
    let mut out_pipe = child.stdout.take().expect("stdout piped");
    let reader = std::thread::spawn(move || {
        let mut buf = Vec::new();
        let mut chunk = [0u8; 4096];
        loop {
            match out_pipe.read(&mut chunk) {
                Ok(0) | Err(_) => break,
                Ok(n) => {
                    if buf.len() < (1 << 20) {
                        buf.extend_from_slice(&chunk[..n]);
                    }
                }
            }
        }
        buf
    });
    let deadline = Instant::now() + Duration::from_secs(30);
    let status = loop {
        if let Some(st) = child.try_wait().map_err(|e| format!("wait {tag}: {e}"))? {
            break st;
        }
        if Instant::now() > deadline {
            let _ = child.kill();
            let _ = child.wait();
            return Err(format!("net_timeout: {tag}"));
        }
        std::thread::sleep(Duration::from_millis(2));
    };
    let bytes = reader.join().unwrap_or_default();
    let text = String::from_utf8_lossy(&bytes).into_owned();
    if !status.success() {
        return Err(format!("guest {tag} exited {status}: {}", text.chars().take(300).collect::<String>()));
    }
    Ok(text)
}

fn unhex(s: &str) -> Vec<u8> {
    if s == "-" {
        return vec![];
    }
    (0..s.len() / 2)
        .map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap_or(0))
        .collect()
}

/// Run one net case. `mutate` swaps the encoder guest for the
/// credit-escape-mutated build (rx guest stays clean).
pub fn run_net(case: &NetCase, mutate: bool) -> Result<NetResult, String> {
    if !case.in_support() {
        return Err("net case out of support".into());
    }
    let build = net_build()?;
    // Encode side.
    let enc_exe = if mutate { &build.enc_mut } else { &build.enc };
    let mut enc_in = String::new();
    let mut enc_expect: Vec<Option<Vec<u8>>> = Vec::new();
    for seg in &case.segs {
        if let Some((ty, body)) = seg.frame_parts() {
            let hex: String = body.iter().map(|b| format!("{b:02x}")).collect();
            enc_in.push_str(&format!(
                "E {} {}\n",
                ty,
                if hex.is_empty() { "-".to_string() } else { hex }
            ));
            enc_expect.push(slip_encode_model(ty, body));
        }
    }
    let enc_out = run_guest(enc_exe, "enc", enc_in.as_bytes(), "net-enc")?;
    let mut encode_ok = true;
    {
        let got: Vec<&str> = enc_out.lines().filter(|l| l.starts_with("ENC")).collect();
        if got.len() != enc_expect.len() {
            encode_ok = false;
        } else {
            for (line, want) in got.iter().zip(&enc_expect) {
                let parts: Vec<&str> = line.split_whitespace().collect();
                match (parts.get(1), want) {
                    (Some(&"-1"), None) => {}
                    (Some(_), Some(w)) => {
                        if parts.len() < 3 || unhex(parts[2]) != *w {
                            encode_ok = false;
                        }
                    }
                    _ => encode_ok = false,
                }
            }
        }
    }
    // RX side over the model-built wire.
    let mut wire = Vec::new();
    for seg in &case.segs {
        wire.extend(seg_wire(seg));
    }
    let mut model = RxModel::default();
    let want_evs = model.feed(&wire);
    let rx_out = run_guest(&build.rx, "rx", &wire, "net-rx")?;
    let rx_events_ok: bool;
    let mut got_stats: Option<(u64, u64, u64, u64)> = None;
    {
        let mut got_evs: Vec<(i32, Option<(u8, Vec<u8>)>)> = Vec::new();
        for line in rx_out.lines() {
            let parts: Vec<&str> = line.split_whitespace().collect();
            if parts.first() == Some(&"EV") && parts.len() >= 5 {
                let rc: i32 = parts[1].parse().unwrap_or(0);
                if rc == 1 {
                    let ty: u8 = parts[2].parse().unwrap_or(0);
                    got_evs.push((rc, Some((ty, unhex(parts[4])))));
                } else {
                    got_evs.push((-1, None));
                }
            } else if parts.first() == Some(&"STATS") && parts.len() >= 5 {
                got_stats = Some((
                    parts[1].parse().unwrap_or(0),
                    parts[2].parse().unwrap_or(0),
                    parts[3].parse().unwrap_or(0),
                    parts[4].parse().unwrap_or(0),
                ));
            }
        }
        rx_events_ok = got_evs == want_evs;
    }
    let counters_ok = got_stats
        .map(|s| s == (model.frames, model.crc_errors, model.oversize, model.resyncs))
        .unwrap_or(false);
    let checks = NetChecks { encode_ok, rx_events_ok, counters_ok };
    let sig = if !encode_ok {
        Some("net:encode_mismatch".to_string())
    } else if !rx_events_ok {
        Some("net:rx_event".to_string())
    } else if !counters_ok {
        Some("net:state_counters".to_string())
    } else {
        None
    };
    let passed = sig.is_none();
    Ok(NetResult {
        checks,
        passed,
        failure_signature: sig,
        wire_len: wire.len(),
        frames: model.frames,
        crc_errors: model.crc_errors,
        oversize: model.oversize,
        resyncs: model.resyncs,
    })
}

/// Artifact paths actually used (for the JSON record).
pub fn net_artifact_map() -> BTreeMap<String, String> {
    let mut m = BTreeMap::new();
    m.insert(
        "slip_crc_c".into(),
        root().join("os/maux/netd/slip_crc.c").display().to_string(),
    );
    if let Ok(b) = net_build() {
        m.insert("net_harness".into(), b.enc.display().to_string());
        m.insert("net_harness_mut".into(), b.enc_mut.display().to_string());
    }
    m
}
