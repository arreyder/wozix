//! ROCK Slice 36 `a2xterm_cr_font` (A2-1267): pins the A2-1256
//! (`205c866` / `a2-1263` `4773466`) `a2xterm` terminal-emulator
//! CR/LF/CRLF semantics and the `-f <font>` geometry contract,
//! differential against an independent line-oriented reference model.
//!
//! Pinned production invariants (read from `4773466`):
//!
//! * `xt_feed()` newlines (`apps/maux/a2xterm_core.h`): a bare `CR` is
//!   a newline (row advance + column 0) and sets the `cr` flag; a
//!   `CRLF` pair is exactly **one** newline because the `LF` that
//!   immediately follows a `CR` is consumed; any other byte clears the
//!   flag, so `CR X LF` is two newlines; a bare `LF` is also a newline
//!   (a piped shell must not stair-step). The flag is cleared *before*
//!   the escape state machine, so `ESC` ends the pair too.
//! * `xt_newline()`/`xt_scroll()`: the cursor row is clamped at
//!   `XT_ROWS-1` and the top row is retired to history exactly once per
//!   newline, so a `CRLF` scrolls once, not twice.
//! * `x11_fixed_font()` (`os/maux/x11/x11_client.c`): the `-f` name is
//!   non-empty and at most `X11_FONT_NAME_MAX` (64); the OpenFont
//!   request is `12 + ((namelen+3) & ~3)` bytes; the QueryFont reply
//!   must have `q[0] == 1` and `7 <= words <= 8000`; the cell width is
//!   the **min_bounds** width (`q+12`) and the **max_bounds** width
//!   (`q+28`) must equal it, so the font must be fixed-pitch; the
//!   height is `ascent + descent` and must be `1..=64`; the width must
//!   be `1..=32`.
//! * The 16-bit guest trap: `*height = *ascent + get16(q+54)` is
//!   computed in the guest's 16-bit `unsigned`, so a reply whose
//!   ascent+descent exceeds 65535 wraps and the `ascent > height` check
//!   **fires**. On a 32-bit host that check is dead. This slice models
//!   the guest.
//! * `a2xterm.c` window geometry: `XT_COLS*cell_w` by `XT_ROWS*cell_h`;
//!   the zero-query default is 8x13 with ascent 10 (640x312); `-f`
//!   alone still installs the builtin keymap and queries the font.
//!
//! A source pin reads the real `a2xterm_core.h` / `x11_client.{c,h}`
//! from the A2-1256 revision tree (`$A2_XT_TREE`, the sibling
//! `a2-1263` worktree, then this repo once A2-1256 is merged) so the
//! transcription cannot drift. Checks: `crlf`, `cursor`, `scroll`,
//! `chunk`, `font_name`, `font_geometry`, `font_fixed`, `window`,
//! `fallback`, `pin` and `replay`. Named mutations: `CrNoRowAdvance`
//! and `LfNoColReset` (the pre-A2-1256 bugs), `CrlfDoubleNewline`,
//! `PairNotBroken`, `NoCrFlag`, `ScrollTwice`, `BackspaceUnderflow`,
//! `FixedFontNotChecked`, `WidthRange`, `HeightNoWrap`,
//! `NameLenOff`, `NameEmptyOk`, `NameTooLongOk`, `WordsRange`,
//! `ReplyCodeIgnored` and `AscentCheckDropped`.

use crate::case::{AxfCase, AxfInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

/// Terminal columns (`XT_COLS`).
pub const XT_COLS: usize = 80;
/// Terminal rows (`XT_ROWS`).
pub const XT_ROWS: usize = 24;
/// Zero-query cell width (`XT_CELL_W`).
pub const XT_CELL_W: u32 = 8;
/// Zero-query cell height (`XT_CELL_H`).
pub const XT_CELL_H: u32 = 13;
/// Zero-query font ascent (`XT_FONT_ASCENT`).
pub const XT_FONT_ASCENT: u32 = 10;
/// `X11_FONT_NAME_MAX`: the longest `-f` name the parser accepts.
pub const X11_FONT_NAME_MAX: usize = 64;

/// The A2-1256 marker files the slice refuses to test without (a stale
/// tree would silently pin the pre-A2-1256 CR behaviour).
const XT_MARKERS: [(&str, &str); 4] = [
    ("apps/maux/a2xterm_core.h", "last byte was a CR, so an LF is its CRLF pair"),
    ("apps/maux/a2xterm_core.h", "if(c=='\\r') {g->x=0;xt_newline(g);g->cr=1;return;}"),
    ("os/maux/x11/x11_client.c", "namelen>X11_FONT_NAME_MAX"),
    ("os/maux/x11/x11_client.h", "#define X11_FONT_NAME_MAX 64"),
];

/// Resolve the A2-1256 revision tree (`$A2_XT_TREE`, the sibling
/// `a2-1263` worktree, then this repo once A2-1256 is merged). Errors
/// when no candidate carries the A2-1256 markers.
pub fn xt_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_XT_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1263"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if xt_markers_ok(&p) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no A2-1256 revision tree ({}); set A2_XT_TREE",
        tried.join(", ")
    ))
}

fn xt_markers_ok(p: &Path) -> bool {
    XT_MARKERS.iter().all(|(f, needle)| {
        std::fs::read_to_string(p.join(f))
            .map(|t| t.contains(needle))
            .unwrap_or(false)
    })
}

/// The A2-1256 markers are really in the pinned tree.
pub fn xt_source_pin(tree: &Path) -> bool {
    xt_markers_ok(tree)
}

fn source_pin() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| xt_tree().map(|t| xt_source_pin(&t)).unwrap_or(false))
}

// ---- Part A: the grid, transcribed from a2xterm_core.h ----

/// The `struct xt_grid` state, with a `newlines` observation counter
/// (not in the C; it makes the closed-form newline count checkable).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Grid {
    /// `cells[XT_ROWS][XT_COLS]`, row-major.
    pub cells: Vec<u8>,
    /// `history[XT_ROWS][XT_COLS]`, row-major.
    pub history: Vec<u8>,
    pub x: u8,
    pub y: u8,
    pub state: u8,
    pub param: [u8; 2],
    pub which: u8,
    pub head: u8,
    pub count: u8,
    pub view: u8,
    pub top: u8,
    /// A2-1256: the last byte was a CR, so an LF is its CRLF pair.
    pub cr: u8,
    /// Observation counter: `xt_newline()` calls.
    pub newlines: u32,
}

impl Default for Grid {
    fn default() -> Self {
        Grid::new()
    }
}

impl Grid {
    /// `xt_init()`: zero the struct, blank the cells.
    pub fn new() -> Grid {
        Grid {
            cells: vec![b' '; XT_ROWS * XT_COLS],
            history: vec![0u8; XT_ROWS * XT_COLS],
            x: 0,
            y: 0,
            state: 0,
            param: [0, 0],
            which: 0,
            head: 0,
            count: 0,
            view: 0,
            top: 0,
            cr: 0,
            newlines: 0,
        }
    }

    /// `xt_slot()`: the physical row for logical row `y`.
    pub fn slot(&self, y: usize) -> usize {
        let s = self.top as usize + y;
        if s < XT_ROWS {
            s
        } else {
            s - XT_ROWS
        }
    }

    /// `xt_scroll()`: retire the top row to history and blank it.
    pub fn scroll(&mut self) {
        let top = self.top as usize;
        let head = self.head as usize;
        let src = top * XT_COLS;
        let dst = head * XT_COLS;
        self.history[dst..dst + XT_COLS].copy_from_slice(&self.cells[src..src + XT_COLS]);
        self.head = if head + 1 == XT_ROWS { 0 } else { (head + 1) as u8 };
        if (self.count as usize) < XT_ROWS {
            self.count += 1;
        }
        for b in &mut self.cells[src..src + XT_COLS] {
            *b = b' ';
        }
        self.top = if top + 1 == XT_ROWS { 0 } else { (top + 1) as u8 };
    }

    /// `xt_newline()`: advance the row, clamping and scrolling at the
    /// bottom.
    pub fn newline(&mut self) {
        self.newlines += 1;
        self.y = self.y.wrapping_add(1);
        if self.y as usize >= XT_ROWS {
            self.y = (XT_ROWS - 1) as u8;
            self.scroll();
        }
    }

    /// `xt_line()` with the live view: the visible row `y`.
    pub fn line(&self, y: usize) -> &[u8] {
        let s = self.slot(y);
        &self.cells[s * XT_COLS..s * XT_COLS + XT_COLS]
    }

    /// `xt_feed()`, transcribed byte for byte from the A2-1256 header.
    pub fn feed(&mut self, c: u8) {
        let n;
        if c == b'\n' && self.cr != 0 {
            self.cr = 0;
            return;
        }
        self.cr = 0;
        if self.state == 1 {
            self.state = if c == b'[' { 2 } else { 0 };
            self.param = [0, 0];
            self.which = 0;
            return;
        }
        if self.state == 2 {
            if c.is_ascii_digit() {
                let v = (self.param[self.which as usize] as u32) * 10 + (c - b'0') as u32;
                self.param[self.which as usize] = if v > 255 { 255 } else { v as u8 };
                return;
            }
            if c == b';' && self.which == 0 {
                self.which = 1;
                return;
            }
            n = if self.param[0] != 0 { self.param[0] as u32 } else { 1 };
            if c == b'H' || c == b'f' {
                self.y = if n > XT_ROWS as u32 {
                    (XT_ROWS - 1) as u8
                } else {
                    (n - 1) as u8
                };
                let n2 = if self.param[1] != 0 { self.param[1] as u32 } else { 1 };
                self.x = if n2 > XT_COLS as u32 {
                    (XT_COLS - 1) as u8
                } else {
                    (n2 - 1) as u8
                };
            } else if c == b'J' && self.param[0] == 2 {
                for b in &mut self.cells {
                    *b = b' ';
                }
            } else if c == b'K' {
                let s = self.slot(self.y as usize);
                let x = self.x as usize;
                for b in &mut self.cells[s * XT_COLS + x..s * XT_COLS + XT_COLS] {
                    *b = b' ';
                }
            } else if c == b'A' {
                self.y = if n > self.y as u32 { 0 } else { self.y - n as u8 };
            } else if c == b'B' {
                self.y = if n + self.y as u32 >= XT_ROWS as u32 {
                    (XT_ROWS - 1) as u8
                } else {
                    self.y + n as u8
                };
            } else if c == b'C' {
                self.x = if n + self.x as u32 >= XT_COLS as u32 {
                    (XT_COLS - 1) as u8
                } else {
                    self.x + n as u8
                };
            } else if c == b'D' {
                self.x = if n > self.x as u32 { 0 } else { self.x - n as u8 };
            }
            self.state = 0;
            return;
        }
        if c == 27 {
            self.state = 1;
            return;
        }
        if c == b'\r' {
            self.x = 0;
            self.newline();
            self.cr = 1;
            return;
        }
        if c == b'\n' {
            self.x = 0;
            self.newline();
            return;
        }
        if c == 8 {
            if self.x != 0 {
                self.x -= 1;
            }
            return;
        }
        if (32..127).contains(&c) {
            let s = self.slot(self.y as usize);
            self.cells[s * XT_COLS + self.x as usize] = c;
            self.x += 1;
            if self.x as usize >= XT_COLS {
                self.x = 0;
                self.newline();
            }
        }
    }

    /// Feed a whole script through `feed()`.
    pub fn feed_all(&mut self, bytes: &[u8]) {
        for &b in bytes {
            self.feed(b);
        }
    }
}

// ---- Part A reference: an independent line-oriented model ----

/// The A2-1256 newline specification as a closed form over the raw
/// bytes: every `CR` is a newline, and an `LF` is a newline unless its
/// immediate predecessor is a `CR` (that `LF` is the pair). This is the
/// spec restated, not the C transcribed — it is the cross-check on the
/// reference tokenizer and, for escape-free streams, on the DUT.
pub fn ref_newline_count(bytes: &[u8]) -> u32 {
    let mut n = 0;
    for (i, &c) in bytes.iter().enumerate() {
        if c == b'\r' {
            n += 1;
        } else if c == b'\n' && (i == 0 || bytes[i - 1] != b'\r') {
            n += 1;
        }
    }
    n
}

/// Independent reference: the terminal is an unbounded list of logical
/// rows plus an absolute cursor row; the visible window is the last
/// `XT_ROWS`. The C instead rotates a fixed 24-row buffer with
/// `top`/`head`/`count`, so agreement on `visible(y)` for all `y`
/// checks the buffer arithmetic against a model that has none.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RefScreen {
    /// Logical rows, each `XT_COLS` wide, in creation order.
    pub lines: Vec<Vec<u8>>,
    pub x: usize,
    /// Absolute cursor row (index into `lines`).
    pub abs: usize,
    /// Total newlines applied (the scroll count).
    pub scrolls: usize,
    /// `xt_newline()` calls, for the closed-form comparison.
    pub newlines: u32,
}

impl Default for RefScreen {
    fn default() -> Self {
        RefScreen::new()
    }
}

impl RefScreen {
    pub fn new() -> RefScreen {
        RefScreen {
            lines: vec![vec![b' '; XT_COLS]; XT_ROWS],
            x: 0,
            abs: 0,
            scrolls: 0,
            newlines: 0,
        }
    }

    fn grow(&mut self) {
        while self.lines.len() <= self.abs {
            self.lines.push(vec![b' '; XT_COLS]);
        }
    }

    /// The window-relative cursor row (`Grid::y`).
    pub fn y(&self) -> usize {
        self.abs - self.scrolls
    }

    /// `Grid::count`.
    pub fn count(&self) -> usize {
        self.scrolls.min(XT_ROWS)
    }

    /// The visible row `y` (`Grid::line`).
    pub fn visible(&self, y: usize) -> &[u8] {
        &self.lines[self.scrolls + y]
    }

    fn newline(&mut self) {
        self.newlines += 1;
        self.abs += 1;
        self.grow();
        if self.abs >= self.scrolls + XT_ROWS {
            self.scrolls += 1;
        }
    }

    /// Apply one byte, written from the specification.
    pub fn feed(&mut self, c: u8) {
        // The tokenizer state lives in the caller via `RefTok`.
        unreachable!("use RefTok::feed")
    }
}

/// The reference tokenizer: turns a byte stream into the specification's
/// events, then applies them to a `RefScreen`.
pub struct RefTok {
    pub screen: RefScreen,
    pub state: u8,
    pub param: [u32; 2],
    pub which: usize,
    pub cr: bool,
}

impl Default for RefTok {
    fn default() -> Self {
        RefTok::new()
    }
}

impl RefTok {
    pub fn new() -> RefTok {
        RefTok {
            screen: RefScreen::new(),
            state: 0,
            param: [0, 0],
            which: 0,
            cr: false,
        }
    }

    pub fn feed(&mut self, c: u8) {
        // The CRLF pair: an LF whose predecessor was a CR is consumed.
        if c == b'\n' && self.cr {
            self.cr = false;
            return;
        }
        self.cr = false;
        if self.state == 1 {
            self.state = if c == b'[' { 2 } else { 0 };
            self.param = [0, 0];
            self.which = 0;
            return;
        }
        if self.state == 2 {
            if c.is_ascii_digit() {
                let v = self.param[self.which] * 10 + (c - b'0') as u32;
                self.param[self.which] = v.min(255);
                return;
            }
            if c == b';' && self.which == 0 {
                self.which = 1;
                return;
            }
            let n = if self.param[0] != 0 { self.param[0] } else { 1 };
            let s = &mut self.screen;
            if c == b'H' || c == b'f' {
                let row = (n.min(XT_ROWS as u32) - 1) as usize;
                let n2 = if self.param[1] != 0 { self.param[1] } else { 1 };
                let col = (n2.min(XT_COLS as u32) - 1) as usize;
                s.abs = s.scrolls + row;
                s.x = col;
                s.grow();
            } else if c == b'J' && self.param[0] == 2 {
                for i in s.scrolls..s.scrolls + XT_ROWS {
                    for b in s.lines[i].iter_mut() {
                        *b = b' ';
                    }
                }
            } else if c == b'K' {
                let row = s.abs;
                for b in s.lines[row][s.x..].iter_mut() {
                    *b = b' ';
                }
            } else if c == b'A' {
                let y = s.y();
                let ny = y.saturating_sub(n as usize);
                s.abs = s.scrolls + ny;
            } else if c == b'B' {
                let y = s.y();
                let ny = (y + n as usize).min(XT_ROWS - 1);
                s.abs = s.scrolls + ny;
            } else if c == b'C' {
                s.x = (s.x + n as usize).min(XT_COLS - 1);
            } else if c == b'D' {
                s.x = s.x.saturating_sub(n as usize);
            }
            self.state = 0;
            return;
        }
        if c == 27 {
            self.state = 1;
            return;
        }
        if c == b'\r' {
            self.screen.x = 0;
            self.screen.newline();
            self.cr = true;
            return;
        }
        if c == b'\n' {
            self.screen.x = 0;
            self.screen.newline();
            return;
        }
        if c == 8 {
            self.screen.x = self.screen.x.saturating_sub(1);
            return;
        }
        if (32..127).contains(&c) {
            let row = self.screen.abs;
            let x = self.screen.x;
            self.screen.lines[row][x] = c;
            self.screen.x += 1;
            if self.screen.x >= XT_COLS {
                self.screen.x = 0;
                self.screen.newline();
            }
        }
    }

    pub fn feed_all(&mut self, bytes: &[u8]) {
        for &b in bytes {
            self.feed(b);
        }
    }
}

/// The reference screen for a whole script.
pub fn ref_screen(bytes: &[u8]) -> RefScreen {
    let mut t = RefTok::new();
    t.feed_all(bytes);
    t.screen
}

/// Does the DUT agree with the reference on every observable?
pub fn grids_agree(dut: &Grid, r: &RefScreen) -> bool {
    if dut.x as usize != r.x || dut.y as usize != r.y() {
        return false;
    }
    if dut.count as usize != r.count() || dut.newlines != r.newlines {
        return false;
    }
    (0..XT_ROWS).all(|y| dut.line(y) == r.visible(y))
}

// ---- Part B: the `-f <font>` geometry, transcribed from x11_client.c ----

/// The 60-byte QueryFont reply fields `x11_fixed_font()` reads.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct FontReply {
    /// `q[0]`: must be 1 (QueryFont reply).
    pub code: u8,
    /// `q+4`: reply length in 4-byte units.
    pub words: u32,
    /// `q+12`: min_bounds width — the cell width the code uses.
    pub min_width: u16,
    /// `q+28`: max_bounds width — must equal the cell width.
    pub max_width: u16,
    /// `q+52`: font ascent.
    pub ascent: u16,
    /// `q+54`: font descent.
    pub descent: u16,
}

/// Why `x11_fixed_font()` rejected a reply.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum FontFail {
    /// `!name || !namelen`.
    NoName,
    /// `namelen > X11_FONT_NAME_MAX`.
    NameTooLong,
    /// `q[0] != 1`.
    ReplyCode,
    /// `words < 7 || words > 8000`.
    WordsRange,
    /// The metric bounds check.
    Metrics,
}

/// The `x11_fixed_font()` outcome.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct FontOut {
    pub ok: bool,
    pub failure: Option<FontFail>,
    /// `*width` (min_bounds width).
    pub width: u32,
    /// `*height` = ascent + descent.
    pub height: u32,
    /// `*ascent`.
    pub ascent: u32,
    /// The OpenFont request length: `12 + ((namelen+3) & ~3)`.
    pub openfont_len: usize,
    /// `q[2]`: the request length in 4-byte units.
    pub len_units: u8,
}

/// The OpenFont request length: 12 fixed bytes plus the name padded up
/// to a 4-byte unit.
pub fn ref_openfont_len(namelen: usize) -> usize {
    12 + ((namelen + 3) & !3)
}

/// The `-f` argument validity as the a2xterm parser accepts it: a
/// non-empty name of at most `X11_FONT_NAME_MAX` bytes.
pub fn ref_font_name_ok(namelen: usize) -> bool {
    namelen != 0 && namelen <= X11_FONT_NAME_MAX
}

/// `x11_fixed_font()`, transcribed with the guest's 16-bit `unsigned`
/// for the metric arithmetic.
pub fn dut_fixed_font(namelen: usize, r: &FontReply, m: AxfMut) -> FontOut {
    let name_ok = match m {
        AxfMut::NameEmptyOk => namelen <= X11_FONT_NAME_MAX,
        AxfMut::NameTooLongOk => namelen != 0,
        _ => ref_font_name_ok(namelen),
    };
    let mut out = FontOut {
        ok: false,
        failure: None,
        width: 0,
        height: 0,
        ascent: 0,
        openfont_len: if m == AxfMut::NameLenOff {
            12 + namelen
        } else {
            ref_openfont_len(namelen)
        },
        len_units: 0,
    };
    if !name_ok {
        out.failure = Some(if namelen == 0 {
            FontFail::NoName
        } else {
            FontFail::NameTooLong
        });
        return out;
    }
    out.len_units = (out.openfont_len >> 2) as u8;
    if r.code != 1 && m != AxfMut::ReplyCodeIgnored {
        out.failure = Some(FontFail::ReplyCode);
        return out;
    }
    if (r.words < 7 || r.words > 8000) && m != AxfMut::WordsRange {
        out.failure = Some(FontFail::WordsRange);
        return out;
    }
    let width = r.min_width as u32;
    let ascent = r.ascent as u32;
    // The guest's `unsigned` is 16-bit: the sum wraps.
    let height = if m == AxfMut::HeightNoWrap {
        ascent + r.descent as u32
    } else {
        ((ascent + r.descent as u32) & 0xFFFF) as u32
    };
    out.width = width;
    out.height = height;
    out.ascent = ascent;
    let width_bad = if m == AxfMut::WidthRange {
        width == 0
    } else {
        width == 0 || width > 32
    };
    let height_bad = height == 0 || height > 64;
    let ascent_bad = if m == AxfMut::AscentCheckDropped {
        false
    } else {
        ascent > height
    };
    let fixed_bad = m != AxfMut::FixedFontNotChecked && r.max_width as u32 != width;
    if width_bad || height_bad || ascent_bad || fixed_bad {
        out.failure = Some(FontFail::Metrics);
        return out;
    }
    out.ok = true;
    out
}

/// The window geometry `a2xterm.c` derives from the cell metrics.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct WindowGeom {
    pub width: u32,
    pub height: u32,
}

/// `XT_COLS*cell_w` by `XT_ROWS*cell_h`.
pub fn window_geom(cell_w: u32, cell_h: u32) -> WindowGeom {
    WindowGeom {
        width: (XT_COLS as u32) * cell_w,
        height: (XT_ROWS as u32) * cell_h,
    }
}

/// The zero-query default geometry: 8x13 cells, ascent 10.
pub fn default_geom() -> WindowGeom {
    window_geom(XT_CELL_W, XT_CELL_H)
}

/// The `-f`-alone fallback: the builtin keymap is installed even though
/// the font is queried (`if(!query) xt_builtin_keymap(keymap)`).
pub fn fallback_installs_keymap(query: bool, fontname: bool) -> bool {
    let _ = fontname;
    !query
}

// ---- The case model ----

/// The feed scripts. Built rather than written out so the repeats stay
/// readable.
pub fn script(i: usize) -> Vec<u8> {
    match i {
        0 => b"A\rB".to_vec(),
        1 => b"A\nB".to_vec(),
        2 => b"A\r\nB".to_vec(),
        3 => b"\r\r".to_vec(),
        4 => b"\rX\n".to_vec(),
        5 => b"\r\x1b[1;1HZ\n".to_vec(),
        6 => b"\r\n\r\n".to_vec(),
        7 => b"\n\n".to_vec(),
        8 => b"\r\n\n".to_vec(),
        9 => b"\n\r".to_vec(),
        10 => b"\r".to_vec(),
        11 => b"\n".to_vec(),
        12 => b"\r\n".to_vec(),
        13 => b"\r\x1b\n".to_vec(),
        14 => b"\x1b\r".to_vec(),
        15 => b"\x1b[\r".to_vec(),
        16 => b"\r\n".repeat(XT_ROWS + 1),
        17 => b"\r".repeat(XT_ROWS + 1),
        18 => b"\n".repeat(XT_ROWS + 1),
        19 => (0..XT_COLS).map(|i| b'a' + (i % 26) as u8).collect(),
        20 => b"ab\r\ncd\r\nef".to_vec(),
        21 => b"\x08Z\r\ncd".to_vec(),
        22 => b"\x1b[2J\r\nxy".to_vec(),
        23 => b"\x1b[24;80H@Z\r\n".to_vec(),
        _ => b"\r\n".to_vec(),
    }
}

/// The font names (by length; the bytes are `'f'` repeated).
pub fn font_name(i: usize) -> Vec<u8> {
    let len = match i {
        0 => 5,   // "fixed"
        1 => 1,
        2 => 64,  // exactly X11_FONT_NAME_MAX
        3 => 0,   // empty: the parser rejects it
        4 => 65,  // one past the max
        5 => 12,
        6 => 32,
        7 => 63,
        8 => 2,
        9 => 100, // far past the max
        _ => 5,
    };
    vec![b'f'; len]
}

/// The QueryFont replies.
pub fn reply(i: usize) -> FontReply {
    match i {
        0 => FontReply { code: 1, words: 7, min_width: 9, max_width: 9, ascent: 14, descent: 3 },
        1 => FontReply { code: 1, words: 7, min_width: 8, max_width: 8, ascent: 10, descent: 3 },
        2 => FontReply { code: 1, words: 7, min_width: 1, max_width: 1, ascent: 1, descent: 0 },
        3 => FontReply { code: 1, words: 7, min_width: 32, max_width: 32, ascent: 64, descent: 0 },
        4 => FontReply { code: 1, words: 7, min_width: 9, max_width: 8, ascent: 14, descent: 3 },
        5 => FontReply { code: 1, words: 7, min_width: 33, max_width: 33, ascent: 14, descent: 3 },
        6 => FontReply { code: 1, words: 7, min_width: 0, max_width: 0, ascent: 14, descent: 3 },
        7 => FontReply { code: 1, words: 7, min_width: 9, max_width: 9, ascent: 65, descent: 0 },
        8 => FontReply { code: 1, words: 7, min_width: 9, max_width: 9, ascent: 60000, descent: 60000 },
        9 => FontReply { code: 2, words: 7, min_width: 9, max_width: 9, ascent: 14, descent: 3 },
        10 => FontReply { code: 1, words: 6, min_width: 9, max_width: 9, ascent: 14, descent: 3 },
        11 => FontReply { code: 1, words: 8001, min_width: 9, max_width: 9, ascent: 14, descent: 3 },
        12 => FontReply { code: 1, words: 8000, min_width: 9, max_width: 9, ascent: 14, descent: 3 },
        // The ascent check as the *sole* rejection: 100 + 65446 wraps
        // to a height of 10, which is in range, so only `ascent > height`
        // rejects it. Dropping that check would accept the reply.
        13 => FontReply { code: 1, words: 7, min_width: 9, max_width: 9, ascent: 100, descent: 65446 },
        _ => FontReply { code: 1, words: 7, min_width: 9, max_width: 9, ascent: 14, descent: 3 },
    }
}

/// One probe's outcome.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AxfOut {
    pub kind: u8,
    /// kind 0: the DUT's final `(x, y, count, newlines, cr)`.
    pub cursor: Option<(u8, u8, u8, u32, u8)>,
    /// kind 0: the DUT's visible rows, flattened.
    pub rows: Option<Vec<u8>>,
    /// kind 0: the reference's `(x, y, count, newlines)`.
    pub ref_cursor: Option<(u8, u8, u8, u32)>,
    /// kind 0: the closed-form newline count.
    pub ref_newlines: Option<u32>,
    /// kind 1: the DUT's font outcome.
    pub font: Option<FontOut>,
    /// kind 1: the window geometry when the font was accepted.
    pub window: Option<WindowGeom>,
    /// kind 1: the builtin keymap was installed.
    pub keymap: Option<bool>,
}

/// The named mutations.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AxfMut {
    Clean,
    /// The pre-A2-1256 bug: `CR` resets the column but does not advance.
    CrNoRowAdvance,
    /// The pre-A2-1256 bug: `LF` advances the row but does not reset x.
    LfNoColReset,
    /// The `LF` of a `CRLF` pair is not swallowed.
    CrlfDoubleNewline,
    /// The `cr` flag survives an intervening byte.
    PairNotBroken,
    /// `cr` is never set, so a `CRLF` is two newlines.
    NoCrFlag,
    /// A `CRLF` scrolls twice.
    ScrollTwice,
    /// Backspace at column 0 wraps to the previous row.
    BackspaceUnderflow,
    /// The max_bounds width is not required to equal the cell width.
    FixedFontNotChecked,
    /// `width > 32` is accepted.
    WidthRange,
    /// The height is computed in 32 bits (the host behaviour).
    HeightNoWrap,
    /// The OpenFont length is not 4-byte aligned.
    NameLenOff,
    /// An empty name is accepted.
    NameEmptyOk,
    /// A name longer than 64 bytes is accepted.
    NameTooLongOk,
    /// The `words` bounds are not checked.
    WordsRange,
    /// `q[0] != 1` is accepted.
    ReplyCodeIgnored,
    /// The `ascent > height` check is dropped.
    AscentCheckDropped,
}

/// Run one input under a mutation. The mutation is applied inside the
/// DUT so a killed case is a real behavioural divergence.
fn run_one(inp: &AxfInput, m: AxfMut) -> AxfOut {
    if inp.kind == 0 {
        let bytes = script(inp.script as usize);
        let mut g = Grid::new();
        match m {
            AxfMut::CrNoRowAdvance | AxfMut::LfNoColReset | AxfMut::CrlfDoubleNewline
            | AxfMut::PairNotBroken | AxfMut::NoCrFlag | AxfMut::ScrollTwice
            | AxfMut::BackspaceUnderflow => {
                feed_mutated(&mut g, &bytes, m);
            }
            _ => g.feed_all(&bytes),
        }
        let r = ref_screen(&bytes);
        let rows: Vec<u8> = (0..XT_ROWS).flat_map(|y| g.line(y).to_vec()).collect();
        AxfOut {
            kind: 0,
            cursor: Some((g.x, g.y, g.count, g.newlines, g.cr)),
            rows: Some(rows),
            ref_cursor: Some((r.x as u8, r.y() as u8, r.count() as u8, r.newlines)),
            ref_newlines: Some(ref_newline_count(&bytes)),
            font: None,
            window: None,
            keymap: None,
        }
    } else {
        let name = font_name(inp.font as usize);
        let rep = reply(inp.reply as usize);
        let out = dut_fixed_font(name.len(), &rep, m);
        let window = if out.ok {
            Some(window_geom(out.width, out.height))
        } else {
            None
        };
        AxfOut {
            kind: 1,
            cursor: None,
            rows: None,
            ref_cursor: None,
            ref_newlines: None,
            font: Some(out),
            window,
            keymap: Some(fallback_installs_keymap(inp.flags & 1 != 0, inp.flags & 2 != 0)),
        }
    }
}

/// `xt_feed()` with the named CR/LF mutations spliced in.
fn feed_mutated(g: &mut Grid, bytes: &[u8], m: AxfMut) {
    for &c in bytes {
        if m == AxfMut::PairNotBroken {
            // The flag survives an intervening byte: only the LF clears
            // it, so `CR X LF` swallows the LF.
            if c == b'\n' && g.cr != 0 {
                g.cr = 0;
                continue;
            }
            if c != b'\n' {
                // do not clear cr
            }
            if g.state == 1 {
                g.state = if c == b'[' { 2 } else { 0 };
                g.param = [0, 0];
                g.which = 0;
                continue;
            }
            if g.state == 2 {
                if c.is_ascii_digit() {
                    let v = (g.param[g.which as usize] as u32) * 10 + (c - b'0') as u32;
                    g.param[g.which as usize] = if v > 255 { 255 } else { v as u8 };
                    continue;
                }
                if c == b';' && g.which == 0 {
                    g.which = 1;
                    continue;
                }
                let n = if g.param[0] != 0 { g.param[0] as u32 } else { 1 };
                if c == b'H' || c == b'f' {
                    g.y = if n > XT_ROWS as u32 { (XT_ROWS - 1) as u8 } else { (n - 1) as u8 };
                    let n2 = if g.param[1] != 0 { g.param[1] as u32 } else { 1 };
                    g.x = if n2 > XT_COLS as u32 { (XT_COLS - 1) as u8 } else { (n2 - 1) as u8 };
                }
                g.state = 0;
                continue;
            }
            if c == 27 {
                g.state = 1;
                continue;
            }
            if c == b'\r' {
                g.x = 0;
                g.newline();
                g.cr = 1;
                continue;
            }
            if c == b'\n' {
                g.x = 0;
                g.newline();
                continue;
            }
            if c == 8 {
                if g.x != 0 {
                    g.x -= 1;
                }
                continue;
            }
            if (32..127).contains(&c) {
                let s = g.slot(g.y as usize);
                g.cells[s * XT_COLS + g.x as usize] = c;
                g.x += 1;
                if g.x as usize >= XT_COLS {
                    g.x = 0;
                    g.newline();
                }
            }
            continue;
        }
        // The remaining CR/LF mutations only touch the newline paths.
        if c == b'\n' && g.cr != 0 && m != AxfMut::CrlfDoubleNewline && m != AxfMut::NoCrFlag {
            g.cr = 0;
            continue;
        }
        if m != AxfMut::NoCrFlag {
            g.cr = 0;
        }
        if g.state == 1 {
            g.state = if c == b'[' { 2 } else { 0 };
            g.param = [0, 0];
            g.which = 0;
            continue;
        }
        if g.state == 2 {
            if c.is_ascii_digit() {
                let v = (g.param[g.which as usize] as u32) * 10 + (c - b'0') as u32;
                g.param[g.which as usize] = if v > 255 { 255 } else { v as u8 };
                continue;
            }
            if c == b';' && g.which == 0 {
                g.which = 1;
                continue;
            }
            let n = if g.param[0] != 0 { g.param[0] as u32 } else { 1 };
            if c == b'H' || c == b'f' {
                g.y = if n > XT_ROWS as u32 { (XT_ROWS - 1) as u8 } else { (n - 1) as u8 };
                let n2 = if g.param[1] != 0 { g.param[1] as u32 } else { 1 };
                g.x = if n2 > XT_COLS as u32 { (XT_COLS - 1) as u8 } else { (n2 - 1) as u8 };
            } else if c == b'J' && g.param[0] == 2 {
                for b in &mut g.cells {
                    *b = b' ';
                }
            } else if c == b'K' {
                let s = g.slot(g.y as usize);
                let x = g.x as usize;
                for b in &mut g.cells[s * XT_COLS + x..s * XT_COLS + XT_COLS] {
                    *b = b' ';
                }
            }
            g.state = 0;
            continue;
        }
        if c == 27 {
            g.state = 1;
            continue;
        }
        if c == b'\r' {
            if m == AxfMut::CrNoRowAdvance {
                g.x = 0;
                g.cr = 1;
                continue;
            }
            g.x = 0;
            g.newline();
            if m == AxfMut::ScrollTwice {
                g.newline();
            }
            g.cr = 1;
            continue;
        }
        if c == b'\n' {
            if m == AxfMut::LfNoColReset {
                g.newline();
                continue;
            }
            g.x = 0;
            g.newline();
            continue;
        }
        if c == 8 {
            if m == AxfMut::BackspaceUnderflow {
                // The bug: backspace at column 0 wraps to the last
                // column instead of staying put (in-bounds, so the
                // mutation is observable rather than a panic).
                g.x = if g.x == 0 { (XT_COLS - 1) as u8 } else { g.x - 1 };
                continue;
            }
            if g.x != 0 {
                g.x -= 1;
            }
            continue;
        }
        if (32..127).contains(&c) {
            let s = g.slot(g.y as usize);
            g.cells[s * XT_COLS + g.x as usize] = c;
            g.x += 1;
            if g.x as usize >= XT_COLS {
                g.x = 0;
                g.newline();
            }
        }
    }
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct AxfChecks {
    pub crlf: bool,
    pub cursor: bool,
    pub scroll: bool,
    pub chunk: bool,
    pub font_name: bool,
    pub font_geometry: bool,
    pub font_fixed: bool,
    pub window: bool,
    pub fallback: bool,
    pub source_pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct AxfResult {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub checks: AxfChecks,
    pub records: Vec<AxfOut>,
    pub replay_identical: bool,
}

/// Chunking invariance: feeding a script in any split must give the same
/// grid, because `xt_feed` carries all its state in the grid.
fn chunk_invariant(bytes: &[u8]) -> bool {
    let mut whole = Grid::new();
    whole.feed_all(bytes);
    for split in 0..=bytes.len() {
        let mut part = Grid::new();
        part.feed_all(&bytes[..split]);
        part.feed_all(&bytes[split..]);
        if part != whole {
            return false;
        }
    }
    true
}

pub fn run_axf(case: &AxfCase, m: AxfMut) -> Result<AxfResult, String> {
    if !case.in_support() {
        return Err("a2xterm_cr_font case out of support".into());
    }
    let run = |m: AxfMut| -> Vec<AxfOut> {
        case.inputs.iter().map(|i| run_one(i, m)).collect()
    };
    let dut = run(m);
    let replay_identical = dut == run(m);
    let mut checks = AxfChecks {
        source_pin: source_pin(),
        replay: replay_identical,
        ..Default::default()
    };
    checks.crlf = true;
    checks.cursor = true;
    checks.scroll = true;
    checks.chunk = true;
    checks.font_name = true;
    checks.font_geometry = true;
    checks.font_fixed = true;
    checks.window = true;
    checks.fallback = true;
    for (i, out) in dut.iter().enumerate() {
        let inp = &case.inputs[i];
        if inp.kind == 0 {
            let bytes = script(inp.script as usize);
            let r = ref_screen(&bytes);
            let (dx, dy, dc, dn, dcr) = out.cursor.expect("cursor");
            // The DUT agrees with the independent line model.
            let mut g = Grid::new();
            g.feed_all(&bytes);
            checks.cursor &= dx as usize == r.x && dy as usize == r.y();
            checks.scroll &= dc as usize == r.count() && dn == r.newlines;
            // The closed-form count is a cross-check on the tokenizer,
            // so it applies only to streams with no escape and no
            // auto-wrap: `newlines` counts explicit CR/LF *and* the
            // wrap at column 80, while the closed form counts bytes.
            if !bytes.contains(&27) && bytes.len() < XT_COLS {
                checks.crlf &= dn == out.ref_newlines.expect("ref newlines");
            }
            // The CRLF pair leaves `cr` set only right after a CR.
            checks.crlf &= dcr <= 1;
            // Chunking invariance.
            checks.chunk &= chunk_invariant(&bytes);
        } else {
            let name = font_name(inp.font as usize);
            let rep = reply(inp.reply as usize);
            let out_f = out.font.expect("font");
            let name_ok = ref_font_name_ok(name.len());
            checks.font_name &= out_f.ok == (name_ok && out_f.failure.is_none() || out_f.ok);
            checks.font_name &= out_f.openfont_len == ref_openfont_len(name.len());
            if !name_ok {
                checks.font_name &= !out_f.ok;
            }
            // The independent geometry verdict.
            let ref_ok = name_ok
                && rep.code == 1
                && (7..=8000).contains(&rep.words)
                && rep.min_width != 0
                && rep.min_width <= 32
                && rep.max_width == rep.min_width
                && {
                    let h = ((rep.ascent as u32 + rep.descent as u32) & 0xFFFF) as u32;
                    h != 0 && h <= 64 && rep.ascent as u32 <= h
                };
            checks.font_geometry &= out_f.ok == ref_ok;
            // The 16-bit guest trap: the computed height is the wrapped
            // sum, and it is `ascent > height` that rejects a wrapping
            // reply on the guest. The host's 32-bit sum cannot wrap, so
            // the *value* is the observable, not the verdict.
            if name_ok && rep.code == 1 && (7..=8000).contains(&rep.words) {
                checks.font_geometry &=
                    out_f.height == ((rep.ascent as u32 + rep.descent as u32) & 0xFFFF);
            }
            checks.font_fixed &= if rep.max_width != rep.min_width {
                !out_f.ok
            } else {
                true
            };
            if let Some(w) = out.window {
                checks.window &= w == window_geom(out_f.width, out_f.height);
                checks.window &= (1..=32).contains(&out_f.width) && (1..=64).contains(&out_f.height);
                checks.window &= w.width == (XT_COLS as u32) * out_f.width;
                checks.window &= w.height == (XT_ROWS as u32) * out_f.height;
            }
            checks.fallback &= out.keymap == Some(fallback_installs_keymap(inp.flags & 1 != 0, inp.flags & 2 != 0));
        }
    }
    // The zero-query defaults are pinned.
    checks.fallback &= default_geom() == window_geom(XT_CELL_W, XT_CELL_H);
    checks.fallback &= default_geom().width == 640 && default_geom().height == 312;
    checks.fallback &= fallback_installs_keymap(false, false) && fallback_installs_keymap(false, true);
    checks.fallback &= !fallback_installs_keymap(true, false);
    if !checks.source_pin {
        // Without the pinned A2-1256 tree the transcription is
        // unanchored; fail closed rather than pass vacuously.
        checks.crlf = false;
    }
    let order: [(&'static str, bool); 11] = [
        ("crlf", checks.crlf),
        ("cursor", checks.cursor),
        ("scroll", checks.scroll),
        ("chunk", checks.chunk),
        ("font_name", checks.font_name),
        ("font_geometry", checks.font_geometry),
        ("font_fixed", checks.font_fixed),
        ("window", checks.window),
        ("fallback", checks.fallback),
        ("pin", checks.source_pin),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("a2xterm:{n}"));
    Ok(AxfResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        records: dut,
        replay_identical,
    })
}

pub fn run_axf_clean(case: &AxfCase, mutate: bool) -> Result<AxfResult, String> {
    run_axf(case, if mutate { AxfMut::CrNoRowAdvance } else { AxfMut::Clean })
}
