//! P3.3/P4.6 `ZX02` decompression slice (A2-1130, ROCK-P2). Compiles the
//! **real** `apps/maux/unzx02_core.h` from the read-only A2-1114 tree
//! (`c6956ef`) with the host gcc and drives `uz_decode` over emitted
//! streams, comparing byte-for-byte (and error-for-error) against a
//! transcription of the same bounded decoder.
//!
//! Cases are token plans, not raw bytes: the plan fixes the payload and
//! the exact ZX02 stream (literal groups, same-offset repeats via
//! `Rep`, long matches via `New` with the interlaced Elias-gamma
//! encoding), so edge shapes are deliberate: 1-byte payloads, 256-byte
//! literal runs, repeat matches, >=256-byte matches, offsets at the
//! 4096 window edge, plus truncations and bit flips for the corrupt /
//! truncated path. `emit` mirrors the lab encoder (`internal/zx02`).
//!
//! Named mutations patch a temp copy of the header: `Offset` drops the
//! back-reference = offset+1 (wrong copies), `DropLastLiteral` changes
//! the literal loop from `while (cnt--)` to `while (--cnt)` (one byte
//! lost plus stream misalignment). The clean header must round-trip.

use crate::case::Zx02Plan;
use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const UZ_WINDOW: usize = 4096;
pub const UZ_MAX_OUT: usize = 0x400000;

#[derive(Clone, Copy, PartialEq, Eq, Debug, Serialize, Deserialize)]
pub enum Zx02Mode {
    Clean,
    /// `z->off = (hi<<8 | lo) + 1` -> `+ 0`.
    Offset,
    /// `while (cnt--)` -> `while (--cnt)` in the literal group.
    DropLastLiteral,
}

/// `unzx02_core.h` from the read-only A2-1114 worktree.
pub const UNZX_REV: &str = "5c6703424d4db31dd5519d388da7cd4e0f71995d";
fn unzx_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "apps/maux/unzx02_core.h", sha: "1e91cc381840d9ca41d581e5df4d5f3aa47a1f4745596d8d82dca8e0b5104f8a" },
    ]
}
pub fn unzx_tree() -> Result<PathBuf, String> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_UNZX_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1114")); }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, UNZX_REV, &unzx_files())
}
pub fn unzx_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![
        ("apps/maux/unzx02_core.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/unzx02_core.h")).unwrap_or_default()) == "1e91cc381840d9ca41d581e5df4d5f3aa47a1f4745596d8d82dca8e0b5104f8a"),
    ]
}
pub fn unzx02_core_path() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_UNZX02_CORE") {
        let p = PathBuf::from(p);
        if p.exists() { return Ok(p); }
        return Err(format!("A2_UNZX02_CORE={} does not exist", p.display()));
    }
    Ok(unzx_tree()?.join("apps/maux/unzx02_core.h"))
}

const HARNESS_C: &str = r#"
#include <stdio.h>
#include <string.h>
#include "unzx02_core.h"

struct mem {
    const unsigned char *in;
    size_t n, i;
    unsigned char *out;
    size_t o, cap;
};

static int mem_get(void *ctx)
{
    struct mem *m = (struct mem *)ctx;
    if (m->i >= m->n)
        return -1;
    return m->in[m->i++];
}

static int mem_put(void *ctx, unsigned char c)
{
    struct mem *m = (struct mem *)ctx;
    if (m->o >= m->cap)
        return -1;
    m->out[m->o++] = c;
    return 0;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int main(void)
{
    static unsigned char in[1 << 20], out[1 << 20];
    static char line[2 << 20];
    struct mem m;
    struct uz z;
    size_t n = 0;
    long r;
    int c;

    if (!fgets(line, sizeof line, stdin))
        return 2;
    for (c = 0; line[c]; c++) {
        int hv;
        if (line[c] == '\n' || line[c] == '\r')
            break;
        hv = hexval(line[c]);
        if (hv < 0 || n >= sizeof in)
            return 2;
        in[n] = (unsigned char)hv;
        if (++n & 1) {
            in[n / 2] = in[n - 1];
        } else {
            in[n / 2 - 1] = (unsigned char)(in[n / 2 - 1] << 4);
        }
    }
    /* redo the hex pack cleanly (the loop above is unreadable) */
    n = 0;
    for (c = 0; line[c]; c++) {
        int hv;
        if (line[c] == '\n' || line[c] == '\r')
            break;
        hv = hexval(line[c]);
        if (hv < 0 || n >= sizeof in)
            return 2;
        if (n & 1) {
            in[n / 2] = (unsigned char)(in[n / 2] | (unsigned)hv);
        } else {
            in[n / 2] = (unsigned char)((unsigned)hv << 4);
        }
        n++;
    }
    n /= 2;

    memset(&m, 0, sizeof m);
    m.in = in;
    m.n = n;
    m.out = out;
    m.cap = sizeof out;
    memset(&z, 0, sizeof z);
    z.get = mem_get;
    z.put = mem_put;
    z.ctx = &m;
    r = uz_decode(&z);
    printf("RC %ld\n", r);
    if (r >= 0) {
        printf("OUT ");
        for (size_t i = 0; i < (size_t)r; i++)
            printf("%02x", out[i]);
        printf("\n");
    }
    return 0;
}
"#;

fn gcc_bin() -> String {
    std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string())
}

fn build_driver(tag: &str, header: &Path) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-zx02-{}-{tag}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("zx02 dir: {e}"))?;
    let src = dir.join("harness.c");
    std::fs::write(&src, HARNESS_C).map_err(|e| format!("write harness: {e}"))?;
    let exe = dir.join("zx02_driver");
    let out = Command::new(gcc_bin())
        .args(["-std=c99", "-O1"])
        .arg("-I")
        .arg(header.parent().unwrap_or(Path::new(".")))
        .arg(&src)
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "gcc zx02 driver failed: {}",
            String::from_utf8_lossy(&out.stderr).chars().take(800).collect::<String>()
        ));
    }
    Ok(exe)
}

fn mutated_header(header: &Path, mode: Zx02Mode) -> Result<PathBuf, String> {
    let text = std::fs::read_to_string(header)
        .map_err(|e| format!("read {}: {e}", header.display()))?;
    let (needle, repl) = match mode {
        Zx02Mode::Clean => return Ok(header.to_path_buf()),
        Zx02Mode::Offset => (
            "z->off = ((offhi << 8) | offlo) + 1;",
            "z->off = ((offhi << 8) | offlo) + 0;",
        ),
        Zx02Mode::DropLastLiteral => (
            "cnt = e ? (unsigned)e : 256;\n            while (cnt--) {",
            "cnt = e ? (unsigned)e : 256;\n            while (--cnt) {",
        ),
    };
    if text.matches(needle).count() != 1 {
        return Err(format!(
            "mutation site: expected exactly one `{needle}`, found {}",
            text.matches(needle).count()
        ));
    }
    let patched = text.replace(needle, repl);
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2ephyra-zx02-mut-{}-{mode:?}",
        std::process::id()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mut dir: {e}"))?;
    let out = dir.join("unzx02_core.h");
    std::fs::write(&out, patched).map_err(|e| format!("write patched header: {e}"))?;
    Ok(out)
}

fn exe(mode: Zx02Mode) -> Result<&'static PathBuf, String> {
    static CLEAN: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static OFFSET: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static DROP: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    let cell = match mode {
        Zx02Mode::Clean => &CLEAN,
        Zx02Mode::Offset => &OFFSET,
        Zx02Mode::DropLastLiteral => &DROP,
    };
    cell.get_or_init(|| {
        let header = unzx02_core_path()?;
        let header = mutated_header(&header, mode)?;
        build_driver(&format!("{mode:?}"), &header)
    })
    .as_ref()
    .map_err(|e| e.clone())
}

// ---- the plan: emit + payload + reference decode ----------------------

fn write_bit(out: &mut Vec<u8>, bit_pos: &mut usize, bit_mask: &mut u8, b: u8) {
    if *bit_mask == 0 {
        *bit_pos = out.len();
        out.push(0);
        *bit_mask = 0x80;
    }
    if b != 0 {
        out[*bit_pos] |= *bit_mask;
    }
    *bit_mask >>= 1;
}

fn write_elias(out: &mut Vec<u8>, bit_pos: &mut usize, bit_mask: &mut u8, v: u16) {
    let v = v as u32;
    let mut hi = 0u32;
    while (1u32 << (hi + 1)) <= v {
        hi += 1;
    }
    for i in (0..hi).rev() {
        write_bit(out, bit_pos, bit_mask, 1);
        write_bit(out, bit_pos, bit_mask, ((v >> i) & 1) as u8);
    }
    write_bit(out, bit_pos, bit_mask, 0);
}

fn write_new_offset(
    out: &mut Vec<u8>,
    bit_pos: &mut usize,
    bit_mask: &mut u8,
    offset: u16,
    length: u16,
) {
    let d = (offset - 1) as u32;
    let msb = (d >> 7) + 1;
    write_elias(out, bit_pos, bit_mask, msb as u16);
    let x = (length - 1) as u32; // 1..=255
    let mut hi = 0u32;
    while (1u32 << (hi + 1)) <= x {
        hi += 1;
    }
    let first_ctrl = if hi > 0 { 1u8 } else { 0 };
    let raw_lsb = (((d & 0x7F) << 1) | first_ctrl as u32) as u8;
    out.push(raw_lsb);
    for i in (0..hi).rev() {
        write_bit(out, bit_pos, bit_mask, ((x >> i) & 1) as u8);
        write_bit(out, bit_pos, bit_mask, if i > 0 { 1 } else { 0 });
    }
}

/// The decoded bytes the plan intends (the round-trip expectation), or an
/// error when the plan itself asks for an out-of-range back-reference
/// (the decoder must reject it; the generator uses these as bound tests).
pub fn payload_of(plan: &Zx02Plan) -> Result<Vec<u8>, String> {
    use crate::case::Zx02Tok::*;
    let mut out: Vec<u8> = Vec::new();
    let mut off: usize = 1;
    for tok in &plan.toks {
        match tok {
            Lit { bytes } => {
                if bytes.is_empty() || bytes.len() > 256 {
                    return Err("literal token length out of 1..=256".into());
                }
                out.extend_from_slice(bytes);
            }
            Rep { len } => {
                if off == 0 || off > out.len() || off > UZ_WINDOW {
                    return Err("rep offset out of range".into());
                }
                for _ in 0..*len {
                    let c = out[out.len() - off];
                    out.push(c);
                }
            }
            New { len, offset } => {
                off = *offset as usize;
                if off == 0 || off > out.len() || off > UZ_WINDOW {
                    return Err("new offset out of range".into());
                }
                for _ in 0..*len {
                    let c = out[out.len() - off];
                    out.push(c);
                }
            }
        }
    }
    Ok(out)
}

/// Emit the ZX02 bitstream for a plan (the lab encoder's transition
/// rules; adjacent Lit/Rep tokens are rejected as unrepresentable).
pub fn emit(plan: &Zx02Plan) -> Result<Vec<u8>, String> {
    use crate::case::Zx02Tok::*;
    let mut out = Vec::new();
    let mut bit_pos = 0usize;
    let mut bit_mask = 0u8;
    let mut prev: Option<&str> = None;
    for tok in &plan.toks {
        let kind = match tok {
            Lit { .. } => "lit",
            Rep { .. } => "rep",
            New { .. } => "new",
        };
        if prev.is_none() && kind != "lit" {
            return Err("the stream must start with a literal group".into());
        }
        match (prev, kind) {
            (None, _) => {}
            (Some("lit"), "lit") => return Err("adjacent literal groups are unrepresentable".into()),
            (Some("lit"), "rep") => write_bit(&mut out, &mut bit_pos, &mut bit_mask, 0),
            (Some("lit"), "new") => write_bit(&mut out, &mut bit_pos, &mut bit_mask, 1),
            (Some("rep"), "rep") => {
                return Err("adjacent rep groups are unrepresentable".into())
            }
            (Some("rep"), "new") => write_bit(&mut out, &mut bit_pos, &mut bit_mask, 1),
            (Some("rep"), "lit") => write_bit(&mut out, &mut bit_pos, &mut bit_mask, 0),
            (Some("new"), "new") => write_bit(&mut out, &mut bit_pos, &mut bit_mask, 1),
            (Some("new"), "lit") => write_bit(&mut out, &mut bit_pos, &mut bit_mask, 0),
            _ => return Err(format!("unrepresentable transition {prev:?} -> {kind}")),
        }
        match tok {
            Lit { bytes } => {
                write_elias(&mut out, &mut bit_pos, &mut bit_mask, bytes.len() as u16);
                out.extend_from_slice(bytes);
            }
            Rep { len } => write_elias(&mut out, &mut bit_pos, &mut bit_mask, *len),
            New { len, offset } => write_new_offset(&mut out, &mut bit_pos, &mut bit_mask, *offset, *len),
        }
        prev = Some(kind);
    }
    // End of stream: bit 1 to the new-offset state, Elias(256) wraps to 0.
    write_bit(&mut out, &mut bit_pos, &mut bit_mask, 1);
    write_elias(&mut out, &mut bit_pos, &mut bit_mask, 256);
    Ok(out)
}

fn apply_end(end: crate::case::Zx02End, stream: &[u8]) -> Result<Vec<u8>, String> {
    use crate::case::Zx02End;
    match end {
        Zx02End::Eos => Ok(stream.to_vec()),
        Zx02End::Truncate(k) => {
            if k as usize >= stream.len() {
                return Err("truncate beyond stream".into());
            }
            Ok(stream[..stream.len() - k as usize].to_vec())
        }
        Zx02End::Flip { index, bit } => {
            if index as usize >= stream.len() || bit > 7 {
                return Err("flip out of range".into());
            }
            let mut s = stream.to_vec();
            s[index as usize] ^= 1 << bit;
            Ok(s)
        }
    }
}

// ---- the reference decoder (mirrors unzx02_core.h exactly) ------------

struct Dec<'a> {
    s: &'a [u8],
    pos: usize,
    bitr: u8,
}

impl Dec<'_> {
    fn byte(&mut self) -> Result<u8, ()> {
        if self.pos >= self.s.len() {
            return Err(());
        }
        let b = self.s[self.pos];
        self.pos += 1;
        Ok(b)
    }

    fn asl(&mut self) -> u8 {
        let c = if self.bitr & 0x80 != 0 { 1 } else { 0 };
        self.bitr <<= 1;
        c
    }

    fn elias(&mut self, init: u8, have_first: bool, first_c: u8) -> Result<u8, ()> {
        let mut a = init;
        if have_first {
            let mut c = first_c;
            while c != 0 {
                if self.bitr == 0x80 {
                    return Err(());
                }
                let b = self.asl();
                a = a.wrapping_shl(1) | b;
                c = self.asl();
                if self.bitr == 0 {
                    let b2 = self.byte()?;
                    c = if b2 & 0x80 != 0 { 1 } else { 0 };
                    self.bitr = (b2 << 1) | 1;
                }
            }
            return Ok(a);
        }
        loop {
            let mut c = self.asl();
            if self.bitr == 0 {
                let b2 = self.byte()?;
                c = if b2 & 0x80 != 0 { 1 } else { 0 };
                self.bitr = (b2 << 1) | 1;
            }
            if c == 0 {
                return Ok(a);
            }
            if self.bitr == 0x80 {
                return Err(());
            }
            let b = self.asl();
            a = a.wrapping_shl(1) | b;
        }
    }
}

/// Exact transcription of `uz_decode` (same bounds, same error paths).
pub fn decode_model(stream: &[u8]) -> Result<Vec<u8>, ()> {
    let mut d = Dec { s: stream, pos: 0, bitr: 0x80 };
    let mut win = [0u8; UZ_WINDOW];
    let mut out: Vec<u8> = Vec::new();
    let mut dpos: u64 = 0;
    let mut off: u64 = 1;
    let mut state: u8 = 0;
    loop {
        if state == 0 {
            let e = d.elias(1, false, 0)?;
            let cnt = if e != 0 { e as usize } else { 256 };
            for _ in 0..cnt {
                let b = d.byte()?;
                if dpos >= UZ_MAX_OUT as u64 {
                    return Err(());
                }
                win[(dpos as usize) & (UZ_WINDOW - 1)] = b;
                out.push(b);
                dpos += 1;
            }
            if d.bitr == 0x80 {
                return Err(());
            }
            state = if d.asl() != 0 { 2 } else { 1 };
        } else if state == 1 {
            let e = d.elias(1, false, 0)?;
            let cnt = if e != 0 { e as usize } else { 256 };
            if off == 0 || off > dpos || off > UZ_WINDOW as u64 {
                return Err(());
            }
            for _ in 0..cnt {
                if dpos >= UZ_MAX_OUT as u64 {
                    return Err(());
                }
                let c = win[((dpos - off) as usize) & (UZ_WINDOW - 1)];
                win[(dpos as usize) & (UZ_WINDOW - 1)] = c;
                out.push(c);
                dpos += 1;
            }
            if d.bitr == 0x80 {
                return Err(());
            }
            state = if d.asl() != 0 { 2 } else { 0 };
        } else {
            let msb = d.elias(1, false, 0)?;
            if msb == 0 {
                return Ok(out);
            }
            let msb = msb.wrapping_sub(1);
            let offhi = (msb >> 1) as u64;
            let raw = d.byte()? as u64;
            let offlo = (((msb & 1) as u64) << 7) | (raw >> 1);
            off = ((offhi << 8) | offlo) + 1;
            if off > dpos || off > UZ_WINDOW as u64 {
                return Err(());
            }
            let xe = d.elias(1, true, (raw & 1) as u8)?;
            let c8 = xe.wrapping_add(1);
            let cnt = if c8 != 0 { c8 as usize } else { 256 };
            for _ in 0..cnt {
                if dpos >= UZ_MAX_OUT as u64 {
                    return Err(());
                }
                let c = win[((dpos - off) as usize) & (UZ_WINDOW - 1)];
                win[(dpos as usize) & (UZ_WINDOW - 1)] = c;
                out.push(c);
                dpos += 1;
            }
            if d.bitr == 0x80 {
                return Err(());
            }
            state = if d.asl() != 0 { 2 } else { 0 };
        }
    }
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct Zx02Checks {
    /// EOS streams: the clean header returns exactly the intended bytes.
    pub roundtrip: bool,
    /// The real decoder agrees with the transcription (rc and bytes).
    pub model: bool,
    /// Two identical driver runs agree.
    pub replay_identical: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct Zx02Result {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub checks: Zx02Checks,
    pub rc: i64,
    pub out_len: usize,
    pub payload_len: usize,
}

fn driver_run(stream: &[u8], mode: Zx02Mode) -> Result<(i64, Vec<u8>), String> {
    let bin = exe(mode).map_err(|e| e.clone())?;
    let mut hex = String::with_capacity(stream.len() * 2);
    for b in stream {
        hex.push_str(&format!("{b:02x}"));
    }
    hex.push('\n');
    let mut child = Command::new(bin)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn zx02 driver: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(hex.as_bytes())
        .map_err(|e| format!("write driver stdin: {e}"))?;
    let out = child.wait_with_output().map_err(|e| format!("driver wait: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "zx02 driver failed: {}",
            String::from_utf8_lossy(&out.stderr).chars().take(400).collect::<String>()
        ));
    }
    let text = String::from_utf8_lossy(&out.stdout);
    let mut rc: Option<i64> = None;
    let mut bytes: Vec<u8> = Vec::new();
    for line in text.lines() {
        if let Some(v) = line.strip_prefix("RC ") {
            rc = v.trim().parse().ok();
        } else if let Some(v) = line.strip_prefix("OUT ") {
            let v = v.trim();
            if v.len() % 2 != 0 {
                return Err("odd OUT hex".into());
            }
            for i in (0..v.len()).step_by(2) {
                bytes.push(u8::from_str_radix(&v[i..i + 2], 16).map_err(|e| e.to_string())?);
            }
        }
    }
    Ok((rc.ok_or("no RC line")?, bytes))
}

pub fn run_zx02_mode(plan: &Zx02Plan, mode: Zx02Mode) -> Result<Zx02Result, String> {
    if !plan.in_support() {
        return Err("zx02 plan out of support".into());
    }
    let expected = payload_of(plan).ok();
    let stream = apply_end(plan.end, &emit(plan)?)?;
    let mutated = mode != Zx02Mode::Clean;
    let (rc, out) = driver_run(&stream, mode)?;
    let (rc2, out2) = driver_run(&stream, mode)?;
    let model = decode_model(&stream);
    let _ = mutated;
    let roundtrip = match plan.end {
        crate::case::Zx02End::Eos => match &expected {
            Some(p) => model.as_ref().ok() == Some(p) && rc as usize == p.len() && out == *p,
            // An out-of-range plan must be refused by the clean decoder.
            None => rc < 0 && model.is_err(),
        },
        _ => true,
    };
    let model_agrees = match &model {
        Ok(bytes) => rc >= 0 && out == *bytes && rc as usize == bytes.len(),
        Err(()) => rc < 0,
    };
    let checks = Zx02Checks {
        roundtrip,
        model: model_agrees,
        replay_identical: rc == rc2 && out == out2,
    };
    let order: [(&'static str, bool); 3] = [
        ("roundtrip", checks.roundtrip),
        ("model", checks.model),
        ("replay", checks.replay_identical),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("zx02:{n}"));
    Ok(Zx02Result {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        rc,
        out_len: out.len(),
        payload_len: expected.as_ref().map(|p| p.len()).unwrap_or(0),
    })
}

/// `mutate = true` selects the off-by-one back-reference offset.
pub fn run_zx02(plan: &Zx02Plan, mutate: bool) -> Result<Zx02Result, String> {
    run_zx02_mode(plan, if mutate { Zx02Mode::Offset } else { Zx02Mode::Clean })
}
