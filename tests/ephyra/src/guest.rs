//! Guest-PC coverage capture (A2-1135, ROCK peer-review `#4` gate 2).
//!
//! Every `a2emu65` child that runs while a capture is active is given
//! `--profile <file>.json`; the emulator's pre-step profile records one
//! sample per executed 65C02 PC with its bank-qualified region
//! (`main:$0300`, `lcb1:$D012`, `aux3:$5000`, ...). The capture unions
//! those locations across runs, derives semantic classes as
//! `<region>:<$page>` plus an IRQ-delivery flag (the fixture's handler
//! page executed), and records bucketed IRQ-window classes when the
//! caller reports the injected cycle.
//!
//! The hook lives in `driver::run_child`, so it covers every slice
//! without touching the slice drivers. Nothing here runs a guest by
//! itself: the caller (`campaign` guest pass / `guestcov` CLI) drives
//! the real fixtures exactly as the slice tests do.

use serde::Deserialize;
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Mutex;

static SEQ: AtomicUsize = AtomicUsize::new(0);

#[derive(Debug, Deserialize)]
struct ProfileFile {
    #[serde(default)]
    cycles: u64,
    #[serde(default)]
    samples: Vec<Sample>,
}

#[derive(Debug, Deserialize)]
struct Sample {
    location: String,
    #[serde(default)]
    cycles: u64,
}

/// One `--profile` file: every executed bank-qualified PC.
#[derive(Clone, Debug, Default)]
pub struct Profile {
    pub cycles: u64,
    pub locations: Vec<(String, u64)>,
}

pub fn parse_profile(path: &Path) -> Result<Profile, String> {
    let text = std::fs::read_to_string(path)
        .map_err(|e| format!("read profile {}: {e}", path.display()))?;
    let f: ProfileFile = serde_json::from_str(&text)
        .map_err(|e| format!("parse profile {}: {e}", path.display()))?;
    Ok(Profile {
        cycles: f.cycles,
        locations: f.samples.into_iter().map(|s| (s.location, s.cycles)).collect(),
    })
}

/// Bank-qualified semantic class of one PC: the region name plus the
/// 256-byte page (`main:$03`, `lcb1:$D0`, `aux3:$50`). Region names come
/// from a2emu65's `profile_name` (`main`, `lcb1`, `lcb2`, `lchi`, `rom`,
/// `auxN`, `auxN-lcbX`).
pub fn class_of(location: &str) -> String {
    match location.rsplit_once(':') {
        Some((region, addr)) if addr.len() >= 3 && addr.starts_with('$') => {
            format!("{region}:${}", &addr[1..3])
        }
        _ => location.to_string(),
    }
}

#[derive(Debug, Default)]
struct State {
    dir: PathBuf,
    handler_prefix: String,
    summary: CaptureSummary,
    last_irq: bool,
}

/// Aggregated guest coverage for one capture window.
#[derive(Clone, Debug, Default)]
pub struct CaptureSummary {
    pub runs: usize,
    pub cycles: u64,
    pub pcs: BTreeSet<String>,
    /// `<page-class>|irq` / `<page-class>|noirq` per run.
    pub classes: BTreeSet<String>,
    /// Runs whose profile executed the fixture's IRQ handler page.
    pub irq_runs: usize,
}

impl CaptureSummary {
    pub fn merge(&mut self, other: CaptureSummary) {
        self.runs += other.runs;
        self.cycles += other.cycles;
        self.irq_runs += other.irq_runs;
        self.pcs.extend(other.pcs);
        self.classes.extend(other.classes);
    }
}

static STATE: Mutex<Option<State>> = Mutex::new(None);

/// Begin capturing profiles into `dir`; `handler_prefix` is the load
/// address of the slice's IRQ handler (e.g. `"lchi:$E1"`), used to mark
/// IRQ-delivery classes.
pub fn begin(dir: &Path, handler_prefix: &str) -> Result<(), String> {
    std::fs::create_dir_all(dir).map_err(|e| format!("create {}: {e}", dir.display()))?;
    let mut s = STATE.lock().unwrap();
    if s.is_some() {
        return Err("guest capture already active".into());
    }
    *s = Some(State {
        dir: dir.to_path_buf(),
        handler_prefix: handler_prefix.to_string(),
        summary: CaptureSummary::default(),
        last_irq: false,
    });
    Ok(())
}

/// Stop capturing and return the aggregate.
pub fn end() -> CaptureSummary {
    let mut s = STATE.lock().unwrap();
    s.take().map(|st| st.summary).unwrap_or_default()
}

pub fn active() -> bool {
    STATE.lock().unwrap().is_some()
}

/// Whether the most recent `a2emu65` run executed the handler page.
pub fn last_run_irq() -> bool {
    STATE.lock().unwrap().as_ref().map(|s| s.last_irq).unwrap_or(false)
}

/// Reserve a unique profile path for one child (called by `run_child`).
pub(crate) fn next_profile_path(tag: &str) -> Option<PathBuf> {
    let s = STATE.lock().unwrap();
    let st = s.as_ref()?;
    let n = SEQ.fetch_add(1, Ordering::Relaxed);
    let safe: String = tag
        .chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '_' })
        .collect();
    Some(st.dir.join(format!("{safe}-{n:05}.json")))
}

/// Read one profile file into the active capture (and delete it).
pub(crate) fn ingest(path: &Path) {
    let profile = match parse_profile(path) {
        Ok(p) => p,
        Err(_) => return,
    };
    let _ = std::fs::remove_file(path);
    let mut s = STATE.lock().unwrap();
    let Some(st) = s.as_mut() else { return };
    let irq = profile.locations.iter().any(|(loc, _)| loc.starts_with(&st.handler_prefix));
    st.last_irq = irq;
    st.summary.runs += 1;
    st.summary.cycles += profile.cycles;
    st.summary.irq_runs += usize::from(irq);
    for (loc, _) in profile.locations {
        let class = class_of(&loc);
        st.summary.classes.insert(format!("{class}|{}", if irq { "irq" } else { "noirq" }));
        st.summary.pcs.insert(loc);
    }
}

/// IRQ-window class for an injected cycle: 128-cycle buckets. Only
/// counted when the handler actually ran (caller checks `last_run_irq`).
pub fn irq_window_class(at: u32) -> String {
    irq_window_class_bucket(at, 128)
}

/// IRQ-window class at an explicit bucket width (Bank-1 offsets use 16).
pub fn irq_window_class_bucket(at: u32, bucket: u32) -> String {
    format!("irq@{}", at / bucket.max(1))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn classes_are_bank_qualified_pages() {
        assert_eq!(class_of("main:$0300"), "main:$03");
        assert_eq!(class_of("lcb1:$D012"), "lcb1:$D0");
        assert_eq!(class_of("aux3:$5000"), "aux3:$50");
        assert_eq!(class_of("aux0-lcb2:$D4FF"), "aux0-lcb2:$D4");
        assert_eq!(class_of("bogus"), "bogus");
    }

    #[test]
    fn profile_parse_reads_locations() {
        let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-guest-{}", std::process::id())));
        std::fs::create_dir_all(&dir).unwrap();
        let p = dir.join("p.json");
        std::fs::write(
            &p,
            r#"{"cycles":42,"samples":[{"location":"main:$0300","cycles":3},{"location":"lcb1:$D000","cycles":9}]}"#,
        )
        .unwrap();
        let prof = parse_profile(&p).unwrap();
        assert_eq!(prof.cycles, 42);
        assert_eq!(prof.locations.len(), 2);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
