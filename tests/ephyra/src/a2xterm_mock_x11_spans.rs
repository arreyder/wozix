//! ROCK Slice 85 `a2xterm_mock_x11_spans` (A2-1464): pin the shipped
//! A2-1428 (`776ec092`) `scripts/a2xterm-mock-x11.py` span-to-row
//! assembly, span-aware exit trigger and finalize-on-timeout. The pinned
//! mock's real `Mock.row()`/`Mock.serve()` are imported under
//! `python3 -I -B` and driven with synthetic X11 request streams, and
//! every observable is compared against an independent Rust model:
//!
//!   span assembly: multi-span `ImageText8` ops at `(x, y)` land at
//!   `col = x/8` in an 80-column row (`col+i` clamped), later spans
//!   overwrite earlier ones, spans may arrive out of order and the row
//!   is `y/cell_h`;
//!   exit trigger: the marker fires when the **assembled** row contains
//!   `expect` (never a single op's text), in either draw order, on any
//!   cell row, exactly once;
//!   finalize-on-timeout: `serve()` always finalizes when the request
//!   stream ends (EOF/timeout), and an incomplete marker never fires.
//!
//! Seven targeted mutations of the pinned script must all be killed.

use crate::case::XmCase;
use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const XM_MOCK_SHA: &str =
    "0cd9351ed93ca3f1444a43d76a3862358bb4ed0c41bc4fa3e34060e2dceb7870";
pub const XM_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";

const REL_MOCK: &str = "scripts/a2xterm-mock-x11.py";

/// The marker the trigger scenarios assemble (`--expect`).
pub const XM_EXPECT: &str = "WOZIX";

/// Resolve the pinned A2-1428 tree via `pin_tree` (env, sibling
/// `a2-1428`, root, then git objects).
pub fn xm_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(
        &xm_candidates(),
        XM_REV,
        &[crate::pin_tree::PinFile { rel: REL_MOCK, sha: XM_MOCK_SHA }],
    )
}

fn xm_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_XTERM_MOCK_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1428"));
    }
    cands.push(root);
    cands
}

pub fn xm_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let s = String::from_utf8_lossy(&rd(REL_MOCK)).into_owned();
    vec![
        ("a2xterm-mock-x11.py sha", crate::sha256::sha256_hex(&rd(REL_MOCK)) == XM_MOCK_SHA),
        ("row assembly", s.contains("line = self.screen.setdefault(ri, [\" \"] * 80)")),
        ("x offset", s.contains("col = x // 8")),
        ("assembled trigger", s.contains("a.expect in \"\".join(self.screen.get(y // a.cell_h, []))")),
        ("finalize on serve end", s.contains("        self.finalize()\n")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match xm_tree() {
        Ok(t) => xm_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum XmMut {
    Clean,
    XmExitSingleOp,
    XmSpanDropped,
    XmSpanNoX,
    XmXDivision16,
    XmRowShift16,
    XmTriggerRowZero,
    XmFinalizeSkipped,
}

pub const XM_MUTATIONS: [XmMut; 7] = [
    XmMut::XmExitSingleOp,
    XmMut::XmSpanDropped,
    XmMut::XmSpanNoX,
    XmMut::XmXDivision16,
    XmMut::XmRowShift16,
    XmMut::XmTriggerRowZero,
    XmMut::XmFinalizeSkipped,
];

impl XmMut {
    fn tag(self) -> &'static str {
        match self {
            XmMut::Clean => "clean",
            XmMut::XmExitSingleOp => "XmExitSingleOp",
            XmMut::XmSpanDropped => "XmSpanDropped",
            XmMut::XmSpanNoX => "XmSpanNoX",
            XmMut::XmXDivision16 => "XmXDivision16",
            XmMut::XmRowShift16 => "XmRowShift16",
            XmMut::XmTriggerRowZero => "XmTriggerRowZero",
            XmMut::XmFinalizeSkipped => "XmFinalizeSkipped",
        }
    }
    fn index(self) -> usize {
        if self == XmMut::Clean {
            return 0;
        }
        XM_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

const TRIGGER_LINE: &str = "a.expect in \"\".join(self.screen.get(y // a.cell_h, [])):";
const ASSIGN_LINE: &str = "                line[col + i] = ch";
const XDIV_LINE: &str = "        col = x // 8                     # 8x13 cells: the harness never -q";
const ROW_LINE: &str = "        ri = y // self.args.cell_h";
const SERVE_FINALIZE: &str = "        self.finalize()\n\n    def finalize(self):";

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn patched(src: &str, mode: XmMut) -> Result<String, String> {
    match mode {
        XmMut::Clean => Ok(src.to_string()),
        XmMut::XmExitSingleOp => one(src, TRIGGER_LINE, "a.expect in text:"),
        XmMut::XmSpanDropped => one(src, ASSIGN_LINE, "                pass"),
        XmMut::XmSpanNoX => one(src, XDIV_LINE, "        col = 0                          # mutated"),
        XmMut::XmXDivision16 => one(src, XDIV_LINE, "        col = x // 16                    # mutated"),
        XmMut::XmRowShift16 => one(src, ROW_LINE, "        ri = y // 16"),
        XmMut::XmTriggerRowZero => one(src, TRIGGER_LINE, "a.expect in \"\".join(self.screen.get(0, [])):"),
        XmMut::XmFinalizeSkipped => one(src, SERVE_FINALIZE, "        pass\n\n    def finalize(self):"),
    }
}

// ---- the python driver ---------------------------------------------------

const XM_DRIVER: &str = r#"import importlib.util, struct, sys, types

spec = importlib.util.spec_from_file_location("a2xterm_mock", sys.argv[1])
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)

EXPECT = "WOZIX"

def args_ns(**kw):
    d = dict(type0="", type1="", expect="!!", max_keycode=25,
             first_frame_rows=25, max_burst=6, win_w=640, win_h=312,
             cell_h=13, key_gap=0.0, timeout=1.0, need_ops=[76])
    d.update(kw)
    return types.SimpleNamespace(**d)

def pkt(op, body=b""):
    total = 4 + len(body)
    words = (total + 3) // 4
    buf = bytearray(words * 4)
    buf[0] = op
    struct.pack_into("<H", buf, 2, words)
    buf[4:4 + len(body)] = body
    return bytes(buf)

def pkt_text(x, y, text):
    tb = text.encode("latin-1")
    total = 16 + len(tb)
    words = (total + 3) // 4
    buf = bytearray(words * 4)
    buf[0] = 76
    buf[1] = len(tb)
    struct.pack_into("<H", buf, 2, words)
    struct.pack_into("<H", buf, 12, x & 0xFFFF)
    struct.pack_into("<H", buf, 14, y & 0xFFFF)
    buf[16:16 + len(tb)] = tb
    return bytes(buf)

class FakeConn:
    def __init__(self, data):
        self.data = data
        self.pos = 0
        self.sent = b""
    def recv(self, n):
        if self.pos >= len(self.data):
            return b""
        c = self.data[self.pos:self.pos + n]
        self.pos += len(c)
        return c
    def sendall(self, b):
        self.sent += bytes(b)
    def settimeout(self, t):
        pass
    def close(self):
        pass

def hex80(line):
    return "".join("%02x" % (ord(ch) & 0xFF) for ch in line)

def span_text(i, ln):
    return chr(ord("a") + i) * ln

def do_assembly(p0, p1, p2, p3, p4, p5, p6, p7):
    m = mod.Mock(args_ns(expect="!!"))
    spans = []
    for i, (col, ln) in enumerate(((p0, p1), (p2, p3), (p4, p5))):
        if ln > 0:
            spans.append((col, span_text(i, ln)))
    if p6 == 1:
        spans.reverse()
    for col, text in spans:
        m.row(p7 * 13, text, col * 8)
    line = "".join(m.screen.get(p7, [" "] * 80))
    full = m.rows[-1][1] if m.rows else ""
    return "0 %s %s" % (hex80(line), "".join("%02x" % ord(c) for c in full) if full else "-")

def do_trigger(p0, p1, p2, p3):
    a = args_ns(type0="T0", type1="T1", expect=EXPECT)
    m = mod.Mock(a)
    reqs = []
    for r in range(24):
        reqs.append(pkt_text(0, r * 13, "r%02d" % r))
    reqs.append(pkt_text(0, 23 * 13, "r23"))
    split = p0
    head = EXPECT[:split]
    tail = EXPECT[split:]
    if p3 == 1:
        tail = tail[:-1]
    pairs = [(4, head), (4 + split, tail)]
    if p1 == 1:
        pairs.reverse()
    for col, text in pairs:
        reqs.append(pkt_text(col * 8, p2 * 13, text))
    conn = FakeConn(b"".join(reqs))
    m.serve(conn, b"\x6c" + b"\x00" * 11)
    row = "".join(m.screen.get(p2, [" "] * 80))
    mi = 1 if m.checks.get("marker_injected") else 0
    fin = 1 if m.checks.get("finalized") else 0
    seen = 1 if m.checks.get("marker_seen") else 0
    return "1 %d %d %d %d %s" % (mi, len(m.typed), fin, seen, hex80(row))

for line in sys.stdin:
    parts = line.split()
    if not parts:
        continue
    kind = int(parts[0])
    if kind == 0:
        print(do_assembly(*(int(x) for x in parts[1:9])))
    else:
        print(do_trigger(*(int(x) for x in parts[1:5])))
"#;

fn build_check(mode: XmMut) -> Result<PathBuf, String> {
    let tree = xm_tree()?;
    let src = std::fs::read_to_string(tree.join(REL_MOCK))
        .map_err(|e| format!("read {REL_MOCK}: {e}"))?;
    let src = patched(&src, mode)?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-xm-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("a2xterm-mock-x11.py"), &src).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.py"), XM_DRIVER).map_err(|e| e.to_string())?;
    Ok(dir)
}

fn build_dir(mode: XmMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 8] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_check(mode)).as_ref().map_err(|e| e.clone())
}

// ---- the Rust model ------------------------------------------------------

fn xm_span_text(i: usize, len: u32) -> Vec<u8> {
    vec![b'a' + i as u8; len as usize]
}

fn xm_apply(row: &mut [u8], col: u32, text: &[u8]) {
    for (j, ch) in text.iter().enumerate() {
        let at = col as usize + j;
        if at < row.len() {
            row[at] = *ch;
        }
    }
}

fn xm_hex(row: &[u8]) -> String {
    row.iter().map(|b| format!("{b:02x}")).collect()
}

fn xm_full_hex(row: &[u8]) -> String {
    let s: String = row.iter().map(|b| *b as char).collect();
    let full = s.trim_end();
    if full.is_empty() {
        "-".to_string()
    } else {
        full.bytes().map(|b| format!("{b:02x}")).collect()
    }
}

/// The assembly model: `(hex80, rstripped-or-dash)`.
fn xm_model_assembly(inp: &crate::case::XmInput) -> (String, String) {
    let mut row = vec![b' '; 80];
    let mut spans: Vec<(usize, u32, u32)> = Vec::new();
    for (i, (col, len)) in [(inp.p0, inp.p1), (inp.p2, inp.p3), (inp.p4, inp.p5)]
        .into_iter()
        .enumerate()
    {
        if len > 0 {
            spans.push((i, col, len));
        }
    }
    if inp.p6 == 1 {
        spans.reverse();
    }
    for (i, col, len) in spans {
        xm_apply(&mut row, col, &xm_span_text(i, len));
    }
    (xm_hex(&row), xm_full_hex(&row))
}

/// The trigger model: `(marker_injected, typed_count, finalized, marker_seen, hex80)`.
fn xm_model_trigger(inp: &crate::case::XmInput) -> (u32, u32, u32, u32, String) {
    let mut row = vec![b' '; 80];
    // The first frame already drew "r<row>" at column 0 of every cell row.
    let prefix = format!("r{:02}", inp.p2);
    for (j, ch) in prefix.bytes().enumerate() {
        if j < row.len() {
            row[j] = ch;
        }
    }
    let split = inp.p0 as usize;
    let head = XM_EXPECT[..split].as_bytes().to_vec();
    let tail_full = XM_EXPECT[split..].as_bytes().to_vec();
    let tail = if inp.p3 == 1 {
        tail_full[..tail_full.len() - 1].to_vec()
    } else {
        tail_full
    };
    let mut spans: Vec<(u32, Vec<u8>)> = vec![
        (4, head),
        (4 + inp.p0, tail),
    ];
    if inp.p1 == 1 {
        spans.reverse();
    }
    let mut fired = false;
    for (col, text) in spans {
        xm_apply(&mut row, col, &text);
        if !fired {
            let line: String = row.iter().map(|b| *b as char).collect();
            if line.contains(XM_EXPECT) {
                fired = true;
            }
        }
    }
    let line: String = row.iter().map(|b| *b as char).collect();
    let seen = line.contains(XM_EXPECT);
    (fired as u32, if fired { 2 } else { 1 }, 1, seen as u32, xm_hex(&row))
}

// ---- the run -------------------------------------------------------------

fn run_driver(dir: &Path, case: &XmCase) -> Result<String, String> {
    let py = std::env::var("A2_PYTHON").unwrap_or_else(|_| "python3".to_string());
    let mut child = Command::new(&py)
        .arg("-I")
        .arg("-B")
        .arg(dir.join("driver.py"))
        .arg(dir.join("a2xterm-mock-x11.py"))
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn {py}: {e}"))?;
    {
        let stdin = child.stdin.as_mut().ok_or("driver stdin")?;
        for inp in &case.inputs {
            writeln!(
                stdin,
                "{} {} {} {} {} {} {} {} {}",
                inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6, inp.p7
            )
            .map_err(|e| format!("write driver stdin: {e}"))?;
        }
    }
    let out = child.wait_with_output().map_err(|e| format!("driver wait: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "driver exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(String::from_utf8_lossy(&out.stdout).into_owned())
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct XmRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_xm(case: &XmCase, mode: XmMut) -> Result<XmRun, String> {
    if !pins_ok() {
        return Err("a2xterm_mock_x11_spans: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_xm_clean(case: &XmCase, _mutate: bool) -> Result<XmRun, String> {
    run_case(case, XmMut::Clean)
}

fn run_case(case: &XmCase, mode: XmMut) -> Result<XmRun, String> {
    if !case.in_support() {
        return Err("a2xterm_mock_x11_spans: case out of support".into());
    }
    let dir = build_dir(mode)?;
    let stdout = run_driver(dir, case)?;
    let lines: Vec<&str> = stdout.lines().collect();
    if lines.len() != case.inputs.len() {
        return Err(format!(
            "a2xterm_mock_x11_spans: driver returned {} lines for {} inputs",
            lines.len(),
            case.inputs.len()
        ));
    }
    let mut failures = Vec::new();
    let mut transcript = String::new();
    for (inp, line) in case.inputs.iter().zip(lines.iter()) {
        let got: Vec<&str> = line.split_whitespace().collect();
        if inp.kind == 0 {
            if got.len() != 3 || got[0] != "0" {
                return Err(format!("a2xterm_mock_x11_spans: bad driver line {line:?}"));
            }
            let (hex, full) = xm_model_assembly(inp);
            let ok = got[1] == hex && got[2] == full;
            transcript.push_str(&format!(
                "assembly p0={} p1={} p2={} p3={} p4={} p5={} order={} row={} exp=({hex},{full}) got=({},{}) {}\n",
                inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6, inp.p7, got[1], got[2],
                if ok { "ok" } else { "FAIL" }
            ));
            if !ok {
                failures.push(format!(
                    "xm:assembly:p0={}:p1={}:exp=({hex},{full}):got=({},{})",
                    inp.p0, inp.p1, got[1], got[2]
                ));
            }
        } else {
            if got.len() != 6 || got[0] != "1" {
                return Err(format!("a2xterm_mock_x11_spans: bad driver line {line:?}"));
            }
            let (mi, ntyped, fin, seen, hex) = xm_model_trigger(inp);
            let g_mi: u32 = got[1].parse().unwrap_or(9);
            let g_ntyped: u32 = got[2].parse().unwrap_or(9);
            let g_fin: u32 = got[3].parse().unwrap_or(9);
            let g_seen: u32 = got[4].parse().unwrap_or(9);
            let ok = g_mi == mi && g_ntyped == ntyped && g_fin == fin && g_seen == seen && got[5] == hex;
            transcript.push_str(&format!(
                "trigger split={} order={} row={} mode={} exp=({mi},{ntyped},{fin},{seen},{hex}) got=({},{},{},{},{}) {}\n",
                inp.p0, inp.p1, inp.p2, inp.p3, g_mi, g_ntyped, g_fin, g_seen, got[5],
                if ok { "ok" } else { "FAIL" }
            ));
            if !ok {
                failures.push(format!(
                    "xm:trigger:split={}:order={}:row={}:mode={}:exp=({mi},{ntyped},{fin},{seen},{hex}):got=({},{},{},{},{})",
                    inp.p0, inp.p1, inp.p2, inp.p3, g_mi, g_ntyped, g_fin, g_seen, got[5]
                ));
            }
        }
    }
    Ok(XmRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `XM_MUTATIONS`.
pub fn xm_witness_case() -> XmCase {
    XmCase { inputs: crate::case::xm_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = xm_witness_case();
        assert!(case.in_support());
        let r = run_xm(&case, XmMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = xm_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in XM_MUTATIONS {
            let r = run_xm(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}
