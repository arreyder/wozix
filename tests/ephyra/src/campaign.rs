//! Consolidated campaign runner (A2-1100, ROCK-P2f `#4`): runs all
//! sixteen ROCK slices (`copy`, `bank1`, `b1c`, `kstat`, `diff`, `proc`, `vfs`, `net`, `ssc`, `ramworks`, `runlevel`, `kstat_mask`, `doas`, `zx02`, `pkg`,
//! `perf`) under fixed seeds with bounded case budgets and emits one
//! machine-readable manifest. HOST/model evidence tier only: every
//! number comes from the deterministic host drivers (`a2emu65`,
//! mos-sim/sim65 guests, host-gcc harnesses), never from hardware.
//!
//! Counting is done in-process around each slice's direct `run_*`
//! entry point (one driver run per case); the Ephyra `check` driver
//! supplies generation/shrinking infrastructure per seed. Mutation
//! kill is probed on up to 6 stored clean cases per slice with that
//! slice's own mutation control. The 2x replay re-runs the first
//! stored case twice and compares the whole serialized results.

use crate::case::{
    BASE_SHA, B1Case, B1cCase, CardState, CopyCase, DiffCase, Direction, DoasCase, DUT_SHA, DUT_TREE, EPHYRA_REV, KstatCase, KstatMaskCase, NetCase, OpKind,
    CExpr, CStmt,
    CompCase, PerfCase, PkgCase, ProcCase, RamworksCase, RunlevelCase, SchedCase, SscCase, Seg, VfsCase, VfsKind, Zx02End, Zx02Plan, Zx02Tok, b1_edge_gen, b1_gen, b1c_gen, copy_edge_gen, copy_gen, diff_gen, doas_gen, kstat_gen, kstat_mask_gen, net_gen, perf_gen, pkg_gen, comp_gen, ramworks_gen, runlevel_gen, sched_gen, ssc_gen, zx02_gen,
    proc_gen, vfs_gen,
    MshCase, MshRedir, NfsCase, NfsOp, NfsReply, msh_redir_gen, nfscp_xdr_gen,
    DfsCase, DfsFault, DfsFile, DfsKind, DfsOp, prodoscp_fatcp_gen,
    NfsCmd, NfsFault, NfsFlowCase, NfsProc, nfscp_flow_gen,
    ChimeAyCase, ChimeAyOp, chime_ay_gen,
    AmnCase, AmnKind, AmnNode, a2minix_populate_gen,
    BczCase, bcz_gen,
    WccCase, wcc_gen,
    HttpdCase, HttpdOp, httpd_gen, HGB_SNAP,
    DmfCase, DmfOp, dmf_gen,
    FdCase, FdOp, fd_gen,
    DcCase, DcOp, dc_gen,
    AbCase, AbInput, ab_gen,
    SiaCase, SiaInput, sia_gen,
    CbCase, CbInput, cb_gen,
    GiaCase, GiaInput, gia_gen,
    AxfCase, AxfInput, axf_gen,
    LvpCase, LvpInput, lvp_gen,
    PtgCase, PtgInput, ptg_gen,
    EdwCase, EdwInput, edw_gen,
    GirCase, GirInput, gir_gen,
    TdoCase, TdoInput, tdo_gen,
    TioCase, TioInput, tio_gen,
    IcpCase, icp_gen,
    RcpCase, rcp_gen,
    HcpCase, HcpOp, hcp_gen,
    TipCase, TipInput, tip_gen,
    PwdbCase, PwdbOp, pwdb_gen,
    SpfCase, spf_gen,
    IttCase, itt_gen, BuhCase, buh_gen, ItrCase, itr_gen, BbCase, bb_gen, BrhCase, brh_gen, ShtCase, sht_gen, AbwCase, abw_gen, BasCase, bas_gen,
    KumCase, kum_gen,
    KurCase, kur_gen,
    MleCase, mle_gen,
    AcuCase, acu_gen,
    SdrCase, sdr_gen,
    UdbCase, udb_gen,
    AcrCase, acr_gen,
    AbhCase, abh_gen,
    SkrCase, skr_gen,
    BucCase, buc_gen,
    CcfCase, ccf_gen,
    CbmCase, cbm_gen,
    AhpCase, ahp_gen,
    CtCase, ct_gen,
    CaCase, ca_gen,
    RfCase, rf_gen,
    PsCase, ps_gen,
    BcCase, bc_gen,
    VfCase, vf_gen,
    VbCase, vb_gen,
    XmCase, xm_gen,
    AncCase, anc_gen,
    TpcCase, tpc_gen,
    WsbCase, wsb_gen,
    CrtCase, crt_gen,
    LscCase, lsc_gen,
    CbgCase, cbg_gen,
    AslCase, asl_gen,
    DctCase, dct_gen,
    Rc3Case, rc3_gen,
    CabCase, cab_gen,
    XtCase, xt_gen,
    OtCase, ot_gen,
    HnCase, hn_gen,
    CwCase, cw_gen,
    PspCase, psp_gen,
    PcgCase, pcg_gen,
    OtpCase, otp_gen,
    IdrCase, idr_gen,
    AfbCase, afb_gen,
    PoeCase, poe_gen,
    ImaCase, ima_gen,
    BpbCase, bpb_gen,
    MfrCase, mfr_gen,
    PerCase, per_gen,
    MspCase, msp_gen,
    AmxCase, amx_gen,
    WspCase, wsp_gen,
    WfbCase, wfb_gen,
    WaoCase, wao_gen,
    PncCase, pnc_gen,
    PdsCase, pds_gen,
    Am2Case, am2_gen,
    WrvCase, wrv_gen,
    WtwCase, wtw_gen,
    WpsCase, wps_gen,
    WmxCase, wmx_gen,
    Am4Case, am4_gen,
    WxrCase, wxr_gen,
    Am5Case, am5_gen,
    PicCase, pic_gen,
    RleCase, rle_gen,
    MRSCase, mrs_gen,
    MSTCase, mst_gen,
    URPCase, urp_gen,
    NicCase, nic_gen,
    TzCase, tzn_gen,
    HsmCase, hsm_gen,
    TsCase, tsw_gen,
    WsvCase, wsv_gen,
    UvCase, uv_gen,
    E2eCase, e2e_gen,
    WsuCase, wsu_gen,
    AfrCase, afr_gen,
    WbcCase, wbc_gen,
    BprCase, bpr_gen,
    FcsCase, fcs_gen,
    WpmCase, wpm_gen,
    MlrCase, mlr_gen,
    MwpCase, mwp_gen,
    D4fCase, d4f_gen,
    HfsCase, hfs_gen,
    CwoCase, cwo_gen,
    Tw9Case, tw9_gen,
    DpcCase, dpc_gen,
    TwnCase, twn_gen,
    CstCase, cst_gen,
    ElbCase, elb_gen,
    Pi0Case, pi0_gen,
    HnwCase, hnw_gen,
    GfrCase, gfr_gen,
    W13Case, w13_gen,
    W14Case, w14_gen,
    W15Case, w15_gen,
    W16Case, w16_gen,
    MpeCase, mpe_gen,
    W17Case, w17_gen,
    Bs4Case, bs4_gen,
    MuhCase, muh_gen,
    StcCase, stc_gen,
    ShgCase, shg_gen,
    NstCase, nst_gen,
    JqrCase, jqr_gen,
    Fd3Case, fd3_gen,
    Kd6Case, kd6_gen,
    AwgCase, awg_gen, HzcCase, hzc_gen, TfpCase, tfp_gen, PscCase, psc_gen, WocCase, woc_gen, WsaCase, wsa_gen, FrpCase, frp_gen, WobCase, wob_gen, AbmCase, abm_gen, FopCase, fop_gen, CsfCase, csf_gen, LmcCase, lmc_gen, PmrCase, pmr_gen, MpaCase, mpa_gen, LxrCase, lxr_gen, CdcCase, cdc_gen, PesCase, pes_gen,
    DbrCase, dbr_gen, MesCase, mes_gen, FcpCase, fcp_gen, DmpCase, dmp_gen, McpCase, mcp_gen,
    DdsCase, dds_gen, TnvCase, tnv_gen,
    FwdCase, fwd_gen, McbCase, mcb_gen,
    WrtCase, wrt_gen,
    MriCase, mri_gen,
    LhiCase, LhiInput, lhi_gen,
    CdfCase, cdf_gen,
    MrrCase, mrr_gen,
    CafCase, caf_gen,
    CoCase, co_gen,
    PtCase, pt_gen,
    HpCase, hp_gen,
    LsCase, ls_gen,
};
use crate::guest::{self, CaptureSummary};
use crate::ticket::FailureRecord;
use ephyra::{Config, check};
use serde::Serialize;
use std::collections::{BTreeMap, BTreeSet};
use std::sync::Mutex;
use std::time::{Duration, Instant};

#[derive(Clone, Debug, Default, Serialize)]
pub struct CycleStats {
    pub count: usize,
    pub total: u64,
    pub min: u64,
    pub max: u64,
}

impl CycleStats {
    fn add(&mut self, c: u64) {
        if self.count == 0 {
            self.min = c;
            self.max = c;
        } else {
            self.min = self.min.min(c);
            self.max = self.max.max(c);
        }
        self.count += 1;
        self.total += c;
    }
}

#[derive(Clone, Debug, Serialize)]
pub struct MutationKill {
    pub killed: bool,
    pub signature: Option<String>,
    pub attempts: usize,
}

#[derive(Clone, Debug, Serialize)]
pub struct SliceReport {
    pub slice: String,
    pub seeds: Vec<u64>,
    /// Cases requested per seed (`--cases`); seeds share the budget.
    pub cases_per_seed: u64,
    pub cases_run: usize,
    pub passed: usize,
    pub failed: usize,
    pub discarded: usize,
    pub wall_seconds: f64,
    pub cases_per_second: f64,
    pub guest_cycles: Option<CycleStats>,
    pub coverage_classes: Vec<String>,
    pub mutation_kill: Option<MutationKill>,
    pub replay_2x_identical: bool,
    /// Captured failure (shrunk counterexample + 2x replay) when this
    /// slice recorded one; absent on green slices and in the manifest of
    /// a clean campaign.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub failure: Option<FailureRecord>,
}

#[derive(Clone, Debug, Serialize)]
pub struct CampaignManifest {
    pub schema: String,
    pub task: String,
    pub evidence_tier: String,
    pub baseline_sha: String,
    pub ephyra_rev: String,
    pub rustc_version: String,
    /// A2-1135: exact device-under-test identity and pins.
    pub dut_sha: String,
    pub dut_pin: String,
    pub dut_build_dir: Option<String>,
    pub pins: BTreeMap<String, String>,
    pub replay_commands: Vec<String>,
    pub cases_per_seed: u64,
    pub seeds: Vec<u64>,
    pub total_wall_seconds: f64,
    pub artifact_sha256: BTreeMap<String, String>,
    /// A2-1135 guest-PC coverage from real `a2emu65 --profile` runs.
    pub guest_runs: usize,
    pub guest_pcs_distinct: usize,
    pub guest_classes_distinct: usize,
    pub guest_irq_runs: usize,
    pub guest_slices: Vec<GuestSlice>,
    pub guest_comparison: Option<GeneratorComparison>,
    pub slices: Vec<SliceReport>,
}

/// Guest coverage for one slice's real fixture runs.
#[derive(Clone, Debug, Serialize)]
pub struct GuestSlice {
    pub slice: String,
    pub handler_page: String,
    pub runs: usize,
    pub pcs_distinct: usize,
    /// Bank-qualified page x delivery-state classes plus the delivered
    /// IRQ-window classes.
    pub classes_distinct: usize,
    pub irq_runs: usize,
    pub irq_windows: usize,
}

#[derive(Clone, Debug, Serialize)]
pub struct GuestSummary {
    pub label: String,
    pub runs: usize,
    pub pcs_distinct: usize,
    pub classes_distinct: usize,
    pub irq_runs: usize,
    pub irq_windows: Vec<String>,
}

/// Equal-budget before/after generator comparison (uniform vs
/// edge-biased), both measured from the same real a2emu65 profiles.
#[derive(Clone, Debug, Serialize)]
pub struct GeneratorComparison {
    pub slice: String,
    pub budget: usize,
    pub uniform: GuestSummary,
    pub edge: GuestSummary,
    pub pcs_delta: i64,
    pub classes_delta: i64,
}

#[derive(Default)]
struct Acc {
    run: usize,
    passed: usize,
    failed: usize,
    discarded: usize,
    cycles: CycleStats,
    has_cycles: bool,
    coverage: BTreeSet<String>,
}

/// A2-1143: which typed-C features a `comp` case exercises (manifest
/// coverage only).
fn comp_features(c: &CompCase) -> Vec<&'static str> {
    fn ex(e: &CExpr, out: &mut Vec<&'static str>) {
        match e {
            CExpr::Mul { a, b } => {
                out.push("mul");
                ex(a, out);
                ex(b, out);
            }
            CExpr::And { a, b } | CExpr::Or { a, b } | CExpr::Xor { a, b } => {
                out.push("bitwise");
                ex(a, out);
                ex(b, out);
            }
            CExpr::Rsh { a, .. } => {
                out.push("rsh");
                ex(a, out);
            }
            CExpr::Shl { a, .. } => {
                out.push("shl");
                ex(a, out);
            }
            CExpr::Neg { a } => {
                out.push("neg");
                ex(a, out);
            }
            CExpr::Lt { a, b } => {
                out.push("cmp");
                ex(a, out);
                ex(b, out);
            }
            CExpr::ArrayV { i } => {
                out.push("index_v");
                ex(i, out);
            }
            CExpr::Add { a, b } | CExpr::Sub { a, b } => {
                ex(a, out);
                ex(b, out);
            }
            _ => {}
        }
    }
    fn st(s: &CStmt, out: &mut Vec<&'static str>) {
        match s {
            CStmt::Set { e, .. }
            | CStmt::Store { e, .. }
            | CStmt::StoreP { e }
            | CStmt::SetFieldY { e }
            | CStmt::SetFieldZ { e } => ex(e, out),
            CStmt::StoreV { i, e } => {
                out.push("store_v");
                ex(i, out);
                ex(e, out);
            }
            CStmt::If { cond, t, e } => {
                out.push("if");
                ex(cond, out);
                for s in t {
                    st(s, out);
                }
                for s in e {
                    st(s, out);
                }
            }
            CStmt::Loop { body, .. } => {
                out.push("loop");
                for s in body {
                    st(s, out);
                }
            }
        }
    }
    let mut out = Vec::new();
    for s in &c.body {
        st(s, &mut out);
    }
    out.sort_unstable();
    out.dedup();
    out
}

fn len_bucket(len: u64) -> String {
    match len {
        0 => "len0".into(),
        1..=31 => "len1_31".into(),
        32..=254 => "len32_254".into(),
        255 => "len255".into(),
        256..=511 => "len256_511".into(),
        _ => "len512p".into(),
    }
}

fn copy_coverage(c: &CopyCase, cov: &mut BTreeSet<String>) {
    cov.insert(len_bucket(c.length as u64));
    cov.insert(format!("card_{:?}", c.card_state).to_lowercase());
    cov.insert(if c.bank == 3 { "bank3".into() } else { "bank_other".into() });
    cov.insert(if c.irq_at_cycle.is_some() { "irq".into() } else { "no_irq".into() });
    cov.insert(match c.direction {
        Direction::CopyIn => "copyin".into(),
        Direction::CopyOut => "copyout".into(),
    });
    if c.src_offset == 0 && c.dst_offset == 0 {
        cov.insert("aligned0".into());
    }
}

/// A2-1206: the campaign budget profile. `Full` is the CLI/discovery
/// behavior (`run_campaign*` and `scripts/run-campaign.sh`); `Ci` is used
/// by the ticket tests and only cuts the fixed per-campaign costs (guest
/// coverage, comp builds, the shrink step budget). The slice set and the
/// `--cases N` case counts are identical in both.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CampaignProfile {
    Full,
    Ci,
}

impl CampaignProfile {
    fn guest_cases(self, cases_per_seed: u64) -> u64 {
        match self {
            CampaignProfile::Full => cases_per_seed.clamp(4, GUEST_BUDGET),
            CampaignProfile::Ci => 1,
        }
    }
    fn comp_cases_per_seed(self, per_seed: u64) -> u64 {
        match self {
            CampaignProfile::Full => per_seed.clamp(1, 4),
            CampaignProfile::Ci => 1,
        }
    }
    /// The comp slice compiles a host gcc + LLVM-MOS pair per case; the CI
    /// profile runs a single case.
    fn comp_seeds<'a>(self, seeds: &'a [u64]) -> &'a [u64] {
        match self {
            CampaignProfile::Full => seeds,
            CampaignProfile::Ci => &seeds[..seeds.len().min(1)],
        }
    }
    /// Per-slice case count for the expensive host-tool slices
    /// (`prodoscp_fatcp` builds an image and runs the host tools per case).
    fn cases(self, cases_per_seed: u64) -> u64 {
        match self {
            CampaignProfile::Full => cases_per_seed,
            CampaignProfile::Ci => 1,
        }
    }
    fn shrink_max_steps(self) -> u64 {
        match self {
            CampaignProfile::Full => 10_000,
            // Step-capped, not time-capped, so a CI shrink stays
            // deterministic across runs.
            CampaignProfile::Ci => 64,
        }
    }
}

thread_local! {
    static CAMPAIGN_PROFILE: std::cell::Cell<CampaignProfile> =
        const { std::cell::Cell::new(CampaignProfile::Full) };
}

fn profile() -> CampaignProfile {
    CAMPAIGN_PROFILE.with(|c| c.get())
}

fn config(name: &str, seed: u64, tests: u64) -> Config {
    let mut cfg = Config::default()
        .name(name.to_string())
        .seed(seed)
        .tests(tests)
        .budget(Duration::from_secs(3600))
        .timeout(Duration::from_secs(7200))
        .failures(2)
        .no_regressions();
    cfg.shrink.max_steps = profile().shrink_max_steps();
    cfg
}

fn finish(
    name: &str,
    seeds: &[u64],
    per_seed: u64,
    start: Instant,
    acc: Acc,
    mutation: Option<MutationKill>,
    replay: bool,
    failure: Option<FailureRecord>,
) -> SliceReport {
    let wall = start.elapsed().as_secs_f64();
    let run = acc.run;
    SliceReport {
        slice: name.to_string(),
        seeds: seeds.to_vec(),
        cases_per_seed: per_seed,
        cases_run: run,
        passed: acc.passed,
        failed: acc.failed,
        discarded: acc.discarded,
        wall_seconds: wall,
        cases_per_second: if wall > 0.0 { run as f64 / wall } else { 0.0 },
        guest_cycles: if acc.has_cycles { Some(acc.cycles) } else { None },
        coverage_classes: acc.coverage.into_iter().collect(),
        mutation_kill: mutation,
        replay_2x_identical: replay,
        failure,
    }
}

fn replay_ok<T: Serialize>(a: &T, b: &T) -> bool {
    serde_json::to_value(a).ok() == serde_json::to_value(b).ok()
        && serde_json::to_value(a).is_ok()
}

fn sha256_file(path: &std::path::Path) -> Option<String> {
    let out = std::process::Command::new("sha256sum")
        .arg(path)
        .output()
        .ok()?;
    if !out.status.success() {
        return None;
    }
    let text = String::from_utf8_lossy(&out.stdout);
    text.split_whitespace().next().map(|s| s.to_string())
}

fn artifact_hashes() -> BTreeMap<String, String> {
    let mut m = BTreeMap::new();
    let add = |prefix: &str, map: BTreeMap<String, String>, m: &mut BTreeMap<String, String>| {
        for (k, v) in map {
            let p = std::path::Path::new(&v);
            if p.is_file() {
                if let Some(h) = sha256_file(p) {
                    m.insert(format!("{prefix}:{k}"), h);
                }
            }
        }
    };
    add("copy", crate::driver::artifact_map(), &mut m);
    add("bank1", crate::bank1::bank1_artifact_map(), &mut m);
    add("b1c", crate::b1c::b1c_artifact_map(), &mut m);
    add("kstat", crate::kstat::kstat_artifact_map(), &mut m);
    add("diff", crate::diff::diff_artifact_map(), &mut m);
    add("proc", crate::proc::proc_artifact_map(), &mut m);
    add("vfs", crate::vfs::vfs_artifact_map(), &mut m);
    add("net", crate::net::net_artifact_map(), &mut m);
    add("perf", crate::perf::perf_artifact_map(), &mut m);
    if let Ok(p) = crate::chime_ay::chime_h_path() {
        if let Some(h) = sha256_file(&p) {
            m.insert("chime:chime_core.h".into(), h);
        }
    }
    if let Ok(p) = crate::nfscp::nfscp_c_path() {
        if let Some(h) = sha256_file(&p) {
            m.insert("nfscp:nfscp.c".into(), h);
        }
    }
    if let Ok(p) = crate::a2minix_populate::a2minix_bin() {
        if let Some(h) = sha256_file(&p) {
            m.insert("a2minix:a2minix".into(), h);
        }
    }
    if let Ok(s) = crate::a2minix_populate::a2minix_src() {
        if let Some(h) = sha256_file(&s.join("internal/a2minix/populate.go")) {
            m.insert("a2minix:populate.go".into(), h);
        }
    }
    if let Ok(arts) = crate::bc_zpage::bcz_artifacts() {
        if let Some(h) = sha256_file(&arts.kernel) {
            m.insert("bc_zpage:MAUXPLAY.SYSTEM".into(), h);
        }
    }
    if let Ok(exe) = std::env::current_exe() {
        if let Some(h) = sha256_file(&exe) {
            m.insert("binary:a2-ephyra".into(), h);
        }
    }
    m
}

fn rustc_version() -> String {
    std::process::Command::new("rustc")
        .arg("--version")
        .output()
        .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
        .unwrap_or_else(|_| "unknown".into())
}


/// Fixed seed for the A2-1135 guest pass; the per-slice generators are
/// seeded from it so the pass is deterministic and independent of the
/// campaign seeds.
const GUEST_SEED: u64 = 0xA2_1135;
/// Cases per slice in the guest pass (also the per-generator budget of
/// the equal-budget comparison).
const GUEST_BUDGET: u64 = 24;

fn which(bin: &str) -> Option<std::path::PathBuf> {
    if bin.contains('/') {
        let p = std::path::PathBuf::from(bin);
        return p.exists().then_some(p);
    }
    let path = std::env::var_os("PATH")?;
    for dir in std::env::split_paths(&path) {
        let p = dir.join(bin);
        if p.is_file() {
            return Some(p);
        }
    }
    None
}

fn sha256_of(path: &std::path::Path) -> Option<String> {
    sha256_file(path)
}

/// Simulator/toolchain pins for the manifest (path + SHA-256 + version).
fn tool_pins() -> BTreeMap<String, String> {
    let mut m = BTreeMap::new();
    let sim = std::env::var("A2EMU65").unwrap_or_else(|_| "a2emu65".into());
    m.insert("simulator".into(), sim.clone());
    if let Some(p) = which(&sim) {
        m.insert("simulator_path".into(), p.display().to_string());
        if let Some(h) = sha256_of(&p) {
            m.insert("simulator_sha256".into(), h);
        }
    }
    if let Ok(cc65) = crate::bank1::cc65_bin() {
        let ca65 = cc65.join("ca65");
        m.insert("ca65_path".into(), ca65.display().to_string());
        if let Some(h) = sha256_of(&ca65) {
            m.insert("ca65_sha256".into(), h);
        }
        if let Ok(out) = std::process::Command::new(&ca65).arg("--version").output() {
            let text = format!(
                "{}{}",
                String::from_utf8_lossy(&out.stdout),
                String::from_utf8_lossy(&out.stderr)
            );
            m.insert(
                "ca65_version".into(),
                text.lines().next().unwrap_or("").trim().into(),
            );
        }
    }
    m
}

fn replay_commands(cases_per_seed: u64) -> Vec<String> {
    let mut v = vec![
        "cargo test --manifest-path tests/ephyra/Cargo.toml".to_string(),
        format!(
            "cargo run --manifest-path tests/ephyra/Cargo.toml -- campaign --cases {cases_per_seed} --out /tmp/campaign-manifest.json"
        ),
        "cargo run --manifest-path tests/ephyra/Cargo.toml -- guestcov --slice copy --cases 24 --out /tmp/guestcov.json".to_string(),
        "cargo run --manifest-path tests/ephyra/Cargo.toml -- b1ccase <case.json>   # one concrete island case".to_string(),
        "cargo run --manifest-path tests/ephyra/Cargo.toml -- kcase <case.json>     # one concrete KSTAT case".to_string(),
        "A2_DUT_BUILD_DIR=$HOME/wozix/a2-1114/build/direct cargo test --test b1c_slice".to_string(),
    ];
    v.shrink_to_fit();
    v
}

fn guest_config(name: &str, tests: u64) -> Config {
    Config::default()
        .name(name.to_string())
        .seed(GUEST_SEED)
        .tests(tests)
        .budget(Duration::from_secs(3600))
        .timeout(Duration::from_secs(7200))
        .failures(1)
        .no_regressions()
}

fn guest_profiles_dir() -> std::path::PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-guest-{}", std::process::id())))
}

/// One slice's guest pass: `budget` cases from the shipped generator,
/// each real fixture run captured from `a2emu65 --profile`.
fn guest_slice<C, G>(
    name: &str,
    handler_page: &str,
    gen: G,
    run: impl Fn(&C) -> Result<(), String>,
    irq_at: impl Fn(&C) -> Option<u32>,
    window_bucket: u32,
    budget: u64,
) -> Result<(GuestSlice, CaptureSummary, BTreeSet<String>), String>
where
    C: Clone + std::fmt::Debug + 'static,
    G: ephyra::Gen<Value = C>,
{
    guest::begin(&guest_profiles_dir(), handler_page)?;
    let windows = Mutex::new(BTreeSet::new());
    check(&guest_config(&format!("guest_{name}"), budget), gen, |case| {
        let _ = run(&case);
        if let Some(at) = irq_at(&case) {
            if guest::last_run_irq() {
                windows
                    .lock()
                    .unwrap()
                    .insert(guest::irq_window_class_bucket(at, window_bucket));
            }
        }
    });
    let sum = guest::end();
    let windows = windows.into_inner().unwrap();
    Ok((
        GuestSlice {
            slice: name.to_string(),
            handler_page: handler_page.to_string(),
            runs: sum.runs,
            pcs_distinct: sum.pcs.len(),
            classes_distinct: sum.classes.len() + windows.len(),
            irq_runs: sum.irq_runs,
            irq_windows: windows.len(),
        },
        sum,
        windows,
    ))
}

/// A2-1135 guest pass over the four real-guest slices.
fn guest_pass(budget: u64) -> (Vec<GuestSlice>, CaptureSummary, BTreeSet<String>) {
    let mut all = CaptureSummary::default();
    let mut windows: BTreeSet<String> = BTreeSet::new();
    let mut out = Vec::new();
    let mut take = |r: Result<(GuestSlice, CaptureSummary, BTreeSet<String>), String>| {
        if let Ok((s, sum, w)) = r {
            all.merge(sum);
            windows.extend(w);
            out.push(s);
        }
    };
    take(guest_slice(
        "copy",
        "main:$40",
        copy_edge_gen(Direction::CopyIn),
        |c: &CopyCase| crate::driver::run_case(c, false).map(|_| ()),
        |c: &CopyCase| c.irq_at_cycle,
        128,
        budget,
    ));
    take(guest_slice(
        "bank1",
        "lchi:$E1",
        b1_edge_gen(),
        |c: &B1Case| crate::bank1::run_b1(c, false).map(|_| ()),
        |c: &B1Case| c.irq_offset,
        16,
        budget,
    ));
    take(guest_slice(
        "b1c",
        "lchi:$E2",
        b1c_gen(),
        |c: &B1cCase| crate::b1c::run_b1c(c, false).map(|_| ()),
        |c: &B1cCase| c.irq_offset,
        16,
        budget,
    ));
    take(guest_slice(
        "kstat",
        "lchi:$E1",
        kstat_gen(),
        |c: &KstatCase| crate::kstat::run_kstat(c, false).map(|_| ()),
        |c: &KstatCase| c.irq_offset,
        32,
        budget,
    ));
    let _ = std::fs::remove_dir_all(guest_profiles_dir());
    (out, all, windows)
}

fn guest_classes(sum: &CaptureSummary, windows: &BTreeSet<String>) -> usize {
    sum.classes.len() + windows.len()
}

fn guest_summary(label: &str, sum: &CaptureSummary, windows: &BTreeSet<String>) -> GuestSummary {
    GuestSummary {
        label: label.to_string(),
        runs: sum.runs,
        pcs_distinct: sum.pcs.len(),
        classes_distinct: guest_classes(sum, windows),
        irq_runs: sum.irq_runs,
        irq_windows: windows.iter().cloned().collect(),
    }
}

/// Run one generator at `budget` cases with profile capture on.
fn measure_copy<G>(label: &str, gen: G, budget: u64) -> Result<GuestSummary, String>
where
    G: ephyra::Gen<Value = CopyCase>,
{
    guest::begin(&guest_profiles_dir(), "main:$40")?;
    let windows = Mutex::new(BTreeSet::new());
    check(&guest_config(&format!("guestcmp_{label}"), budget), gen, |case| {
        let _ = crate::driver::run_case(&case, false);
        if let Some(at) = case.irq_at_cycle {
            if guest::last_run_irq() {
                windows.lock().unwrap().insert(guest::irq_window_class(at));
            }
        }
    });
    let sum = guest::end();
    let windows = windows.into_inner().unwrap();
    Ok(guest_summary(label, &sum, &windows))
}

/// Run one Bank-1 generator at `budget` cases with profile capture on;
/// a delivered IRQ (handler page executed) is recorded as an IRQ-window
/// class at the case's sweep offset (16-cycle buckets).
fn measure_bank1<G>(label: &str, gen: G, budget: u64) -> Result<GuestSummary, String>
where
    G: ephyra::Gen<Value = B1Case>,
{
    guest::begin(&guest_profiles_dir(), "lchi:$E1")?;
    let windows = Mutex::new(BTreeSet::new());
    check(&guest_config(&format!("guestcmp_{label}"), budget), gen, |case| {
        let _ = crate::bank1::run_b1(&case, false);
        if let Some(off) = case.irq_offset {
            if guest::last_run_irq() {
                windows
                    .lock()
                    .unwrap()
                    .insert(guest::irq_window_class_bucket(off, 16));
            }
        }
    });
    let sum = guest::end();
    let windows = windows.into_inner().unwrap();
    Ok(guest_summary(label, &sum, &windows))
}

/// A2-1135 equal-budget comparison: the shipped uniform generator vs
/// the edge-biased/targeted one, both on real `a2emu65` profiles.
/// `copy` compares COPYIN layouts (uniform 0..4000 IRQ draws vs
/// length-scaled windows); `bank1` compares the whole 0..880 IRQ sweep
/// vs the dense lattice across the fixture's protected call window.
pub fn guest_comparison(slice: &str, budget: u64) -> Result<GeneratorComparison, String> {
    let (uniform, edge) = match slice {
        "copy" => (
            measure_copy("uniform", copy_gen(Direction::CopyIn), budget)?,
            measure_copy("edge", copy_edge_gen(Direction::CopyIn), budget)?,
        ),
        "bank1" => (
            measure_bank1("uniform", b1_gen(), budget)?,
            measure_bank1("edge", b1_edge_gen(), budget)?,
        ),
        other => return Err(format!("guest_comparison: unsupported slice {other}")),
    };
    let _ = std::fs::remove_dir_all(guest_profiles_dir());
    Ok(GeneratorComparison {
        slice: slice.to_string(),
        budget: budget as usize,
        pcs_delta: edge.pcs_distinct as i64 - uniform.pcs_distinct as i64,
        classes_delta: edge.classes_distinct as i64 - uniform.classes_distinct as i64,
        uniform,
        edge,
    })
}

const STORE: usize = 6;

fn run_copy(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CopyCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(
            &config("campaign_copy", seed, per_seed),
            copy_gen(Direction::CopyIn),
            |case: CopyCase| {
                let mut a = acc.lock().unwrap();
                a.run += 1;
                if !case.in_support() {
                    a.discarded += 1;
                    return;
                }
                copy_coverage(&case, &mut a.coverage);
                match crate::driver::run_case(&case, false) {
                    Ok(r) => {
                        a.has_cycles = true;
                        a.cycles.add(r.cycles);
                        if r.passed { a.passed += 1 } else { a.failed += 1 }
                    }
                    Err(_) => a.failed += 1,
                }
                let mut s = stored.lock().unwrap();
                if s.len() < STORE {
                    s.push(case);
                }
            },
        );
    }
    let stored = stored.into_inner().unwrap();
    let start = Instant::now();
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::driver::run_case(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::driver::run_case(c, false), crate::driver::run_case(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    let _ = start;
    finish("copy", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_bank1(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<B1Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_bank1", seed, per_seed), b1_gen(), |case: B1Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert("newfd_ge8".into());
            a.coverage.insert(if case.irq_offset.is_some() { "irq".into() } else { "no_irq".into() });
            a.coverage.insert(format!("oft_{:02x}", case.oft_type));
            match crate::bank1::run_b1(&case, false) {
                Ok(r) => {
                    a.has_cycles = true;
                    a.cycles.add(r.cycles);
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let stored = stored.into_inner().unwrap();
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::bank1::run_b1(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::bank1::run_b1(c, false), crate::bank1::run_b1(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("bank1", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_diff_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<DiffCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_diff", seed, per_seed), diff_gen(), |case: DiffCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(len_bucket(case.data.len() as u64));
            match crate::diff::run_diff(&case, false) {
                Ok(r) => {
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let stored = stored.into_inner().unwrap();
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::diff::run_diff(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::diff::run_diff(c, false), crate::diff::run_diff(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("diff", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_proc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<ProcCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_proc", seed, per_seed), proc_gen(), |case: ProcCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(match case.ops.len() {
                0 => "ops0".into(),
                1..=7 => "ops1_7".into(),
                8..=23 => "ops8_23".into(),
                _ => "ops24".into(),
            });
            for op in &case.ops {
                a.coverage.insert(format!("op_{:?}", op.kind).to_lowercase());
                if op.bank2 {
                    a.coverage.insert("bank2_entry".into());
                }
            }
            match crate::proc::run_proc(&case, false) {
                Ok(r) => {
                    a.has_cycles = true;
                    a.cycles.add(r.cycles);
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let stored = stored.into_inner().unwrap();
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::proc::run_proc(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::proc::run_proc(c, false), crate::proc::run_proc(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("proc", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_vfs_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<VfsCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_vfs", seed, per_seed), vfs_gen(), |case: VfsCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(if case.cut.is_some() { "crash_cut".into() } else { "no_cut".into() });
            a.coverage.insert(if case.mixed {
                "mixed".into()
            } else if case.tmpfs {
                "tmpfs".into()
            } else {
                "minix".into()
            });
            a.coverage.insert(if case.sync == crate::case::VfsSync::Buffered {
                "buffered".into()
            } else {
                "per_op".into()
            });
            for op in &case.ops {
                a.coverage.insert(format!("vfs_{:?}", op.kind).to_lowercase());
            }
            match crate::vfs::run_vfs(&case, false) {
                Ok(r) => {
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let stored = stored.into_inner().unwrap();
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::vfs::run_vfs(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::vfs::run_vfs(c, false), crate::vfs::run_vfs(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("vfs", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_net_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<NetCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_net", seed, per_seed), net_gen(), |case: NetCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for seg in &case.segs {
                a.coverage.insert(match seg {
                    Seg::Frame { .. } => "seg_frame".into(),
                    Seg::Corrupt { .. } => "seg_corrupt".into(),
                    Seg::Truncated { .. } => "seg_truncated".into(),
                    Seg::Raw(_) => "seg_raw".into(),
                    Seg::Oversize => "seg_oversize".into(),
                });
            }
            match crate::net::run_net(&case, false) {
                Ok(r) => {
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let stored = stored.into_inner().unwrap();
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::net::run_net(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::net::run_net(c, false), crate::net::run_net(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("net", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

/// A schedule the pre-0026 (released-during-write) gating must drop from
/// (the mandatory mutation-kill probe is never vacuous).
fn ssc_killable() -> SscCase {
    SscCase {
        initial_bytes: 200,
        burst: 100,
        inflight: 0,
        write_windows: 1,
        write_cycles: 200_000,
        read_windows: 0,
        read_cycles: 1_000,
        resume_cycles: 0,
    }
}

fn run_ssc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<SscCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_ssc", seed, per_seed), ssc_gen(), |case: SscCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(format!(
                "write_{}",
                if case.write_cycles <= 10_000 { "short" } else if case.write_cycles <= 100_000 { "mid" } else { "long" }
            ));
            a.coverage.insert(format!("windows_{}", case.write_windows as u32 + case.read_windows as u32));
            a.coverage.insert(format!("inflight_{}", case.inflight));
            match crate::ssc::run_ssc(&case, false) {
                Ok(r) => {
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // The first stored case is the mandatory probe target: make it the
    // schedule the pre-0024 sampler drops from, so the mutation kill
    // reports the original bug (`ssc:no_drop`) rather than a softer
    // water-hold miss.
    if !stored.is_empty() {
        stored[0] = ssc_killable();
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::ssc::run_ssc(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::ssc::run_ssc(c, false), crate::ssc::run_ssc(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("ssc", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_ramworks_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<RamworksCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_ramworks", seed, per_seed), ramworks_gen(), |case: RamworksCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(format!(
                "banks_{}",
                match case.banks {
                    4..=7 => "4_7",
                    8..=15 => "8_15",
                    16..=47 => "16_47",
                    48..=63 => "48_63",
                    _ => "64p",
                }
            ));
            a.coverage.insert(if case.tmpfs_build { "tmpfs_build".into() } else { "no_tmpfs".into() });
            match crate::ramworks::run_ramworks(&case, false) {
                Ok(r) => {
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let stored = stored.into_inner().unwrap();
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::ramworks::run_ramworks(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::ramworks::run_ramworks(c, false),
            crate::ramworks::run_ramworks(c, false),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("ramworks", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_runlevel_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<RunlevelCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_runlevel", seed, per_seed), runlevel_gen(), |case: RunlevelCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(format!("level_{}", case.default_runlevel));
            a.coverage.insert(if case.cmdline.is_empty() { "no_cmdline".into() } else { "cmdline".into() });
            a.coverage.insert(if case.enable.iter().any(|e| *e != -1) { "override".into() } else { "no_override".into() });
            match crate::runlevel::run_runlevel(&case, false) {
                Ok(r) => {
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // The dmesg-preset mutation only diverges when the level-2 preset is
    // what decides dmesg: pin a no-override level-2 case for the probe.
    if !stored.is_empty() {
        stored[0] = RunlevelCase { default_runlevel: 2, enable: [-1; 7], cmdline: Vec::new() };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::runlevel::run_runlevel(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::runlevel::run_runlevel(c, false),
            crate::runlevel::run_runlevel(c, false),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("runlevel", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_kstat_mask_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<KstatMaskCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_kstat_mask", seed, per_seed), kstat_mask_gen(), |case: KstatMaskCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let live = crate::kstat_mask::live_slots(&case);
            for s in [0u8, 7, 8, 39, 40, 47] {
                if live.contains(&s) {
                    a.coverage.insert(format!("slot_{s}"));
                }
            }
            if live.len() == crate::kstat_mask::PCB_SLOTS {
                a.coverage.insert("full_table".into());
            }
            if case.ops.iter().any(|op| matches!(op, crate::case::PcbOp::SpawnNext { .. })) {
                a.coverage.insert("spawn_next".into());
            }
            if case.ops.iter().any(|op| matches!(op, crate::case::PcbOp::Reap { .. })) {
                a.coverage.insert("reap".into());
            }
            if case.ops.iter().any(|op| matches!(op, crate::case::PcbOp::Zombie { .. })) {
                a.coverage.insert("zombie".into());
            }
            match crate::kstat_mask::run_kstat_mask(&case, false) {
                Ok(r) => {
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // The mutation kills whenever any slot is live; pin slot 0 + slot 47
    // so both boundary bits and the top byte are exercised.
    if !stored.is_empty() {
        stored[0] = KstatMaskCase {
            ops: vec![
                crate::case::PcbOp::Spawn { slot: 0, state: 1 },
                crate::case::PcbOp::Spawn { slot: 47, state: 1 },
            ],
        };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::kstat_mask::run_kstat_mask(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::kstat_mask::run_kstat_mask(c, false),
            crate::kstat_mask::run_kstat_mask(c, false),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("kstat_mask", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_doas_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<DoasCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_doas", seed, per_seed), doas_gen(), |case: DoasCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let model = crate::doas::model(&case);
            a.coverage.insert(match model.matched {
                Some(_) => "match".into(),
                None => "no_match".into(),
            });
            if model.nmatch >= 2 {
                a.coverage.insert("precedence".into());
            }
            if model.nopass {
                a.coverage.insert("nopass".into());
            }
            if model.rules.iter().any(|r| r.is_group) {
                a.coverage.insert("group".into());
            }
            if model.rules.iter().any(|r| !r.cmd.is_empty()) {
                a.coverage.insert("cmd".into());
            }
            if case.lines.iter().any(|l| matches!(l, crate::case::DoasLine::Bad(_))) {
                a.coverage.insert("malformed".into());
            }
            match crate::doas::run_doas(&case, false) {
                Ok(r) => {
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Precedence pin: two matching rules with opposite actions; the
    // last-match mutation must flip the decision.
    if !stored.is_empty() {
        stored[0] = DoasCase {
            lines: vec![
                crate::case::DoasLine::Rule(crate::case::DoasRuleCase {
                    action: 1,
                    nopass: true,
                    is_group: false,
                    subject: "alice".into(),
                    target: String::new(),
                    cmd: String::new(),
                }),
                crate::case::DoasLine::Rule(crate::case::DoasRuleCase {
                    action: 0,
                    nopass: false,
                    is_group: false,
                    subject: "alice".into(),
                    target: String::new(),
                    cmd: String::new(),
                }),
            ],
            user: "alice".into(),
            groups: Vec::new(),
            target: "root".into(),
            cmd: "/bin/ls".into(),
        };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::doas::run_doas(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::doas::run_doas(c, false), crate::doas::run_doas(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("doas", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_zx02_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<Zx02Plan>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_zx02", seed, per_seed), zx02_gen(), |case: Zx02Plan| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(match case.end {
                Zx02End::Eos => "eos".into(),
                Zx02End::Truncate(_) => "truncated".into(),
                Zx02End::Flip { .. } => "flipped".into(),
            });
            if case.toks.iter().any(|t| matches!(t, Zx02Tok::Lit { bytes } if bytes.len() >= 256)) {
                a.coverage.insert("lit256".into());
            }
            if case.toks.iter().any(|t| matches!(t, Zx02Tok::Rep { .. })) {
                a.coverage.insert("repeat".into());
            }
            if case.toks.iter().any(|t| matches!(t, Zx02Tok::New { offset, .. } if *offset > 1)) {
                a.coverage.insert("new_offset".into());
            }
            if case.toks.len() >= 3 {
                a.coverage.insert("multi_token".into());
            }
            match crate::zx02::run_zx02(&case, false) {
                Ok(r) => {
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // The offset mutation needs a back-reference; pin a literal + a
    // 3-byte-offset match so both a copy and the top of the window run.
    if !stored.is_empty() {
        stored[0] = Zx02Plan {
            toks: vec![
                Zx02Tok::Lit { bytes: b"abc".to_vec() },
                Zx02Tok::New { len: 8, offset: 3 },
            ],
            end: Zx02End::Eos,
        };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::zx02::run_zx02(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::zx02::run_zx02(c, false), crate::zx02::run_zx02(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("zx02", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_pkg_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PkgCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_pkg", seed, per_seed), pkg_gen(), |case: PkgCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(if case.repos.len() > 1 { "multi_repo".into() } else { "one_repo".into() });
            if case.repos.iter().any(|r| r.origin.is_some()) {
                a.coverage.insert("with_origin".into());
            }
            if case.repos.iter().any(|r| r.lines.iter().any(|l| l.starts_with('#') || crate::pkg::parse_index(std::slice::from_ref(l)).is_err())) {
                a.coverage.insert("malformed_or_comment".into());
            }
            if case.installed.iter().any(|l| l.matches('|').count() != 2) {
                a.coverage.insert("installed_malformed".into());
            }
            match crate::pkg::run_pkg(&case, false) {
                Ok(r) => {
                    a.coverage.insert(if r.rc == 0 { "rc_ok".into() } else { "rc_err".into() });
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // The NoVerify mutation needs a payload whose SHA-256 disagrees with
    // the index: clean must refuse, mutated must install.
    if !stored.is_empty() {
        let zeros = "0".repeat(64);
        stored[0] = PkgCase {
            origins: vec![crate::case::PkgOrigin {
                label: "o0".into(),
                files: vec![("files/app.bin".into(), b"hi".to_vec())],
            }],
            repos: vec![crate::case::PkgRepo {
                origin: Some("o0".into()),
                lines: vec![format!("app|1.0|2|{zeros}|files/app.bin|s")],
            }],
            installed: vec![format!("app|0.0|{zeros}")],
            prior: Vec::new(),
        };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::pkg::run_pkg(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::pkg::run_pkg(c, false), crate::pkg::run_pkg(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("pkg", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_perf_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PerfCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_perf", seed, per_seed), perf_gen(), |case: PerfCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            copy_coverage(&case.case, &mut a.coverage);
            match crate::perf::run_perf(&case, false) {
                Ok(r) => {
                    a.has_cycles = true;
                    a.cycles.add(r.cycles);
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let stored = stored.into_inner().unwrap();
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::perf::run_perf(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::perf::run_perf(c, false), crate::perf::run_perf(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("perf", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_b1c_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<B1cCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_b1c", seed, per_seed), b1c_gen(), |case: B1cCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(if case.pstat_slot >= 48 {
                "pstat_inval".into()
            } else {
                "pstat_mode0".into()
            });
            a.coverage.insert(match case.action {
                0 => "action_dfl".into(),
                1 => "action_ign".into(),
                _ => "action_catch".into(),
            });
            a.coverage
                .insert(if case.irq_offset.is_some() { "irq".into() } else { "no_irq".into() });
            match crate::b1c::run_b1c(&case, false) {
                Ok(r) => {
                    a.has_cycles = true;
                    a.cycles.add(r.cycles);
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // The PSTAT-vector mutation only kills a valid-slot case; keep one
    // stored so the mandatory probe is not vacuous.
    if !stored.iter().any(|c| c.pstat_slot < 48) && !stored.is_empty() {
        let last = stored.len() - 1;
        stored[last] = B1cCase { pstat_slot: 0, signo: 1, action: 2, irq_offset: None };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::b1c::run_b1c(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::b1c::run_b1c(c, false), crate::b1c::run_b1c(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("b1c", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_kstat_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<KstatCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_kstat", seed, per_seed), kstat_gen(), |case: KstatCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let live = case.states.iter().filter(|&&s| s != 0).count();
            a.coverage.insert(format!("live_{}", if live == 0 { "0" } else if live <= 8 { "1_8" } else if live <= 32 { "9_32" } else { "33_48" }));
            a.coverage
                .insert(if case.irq_offset.is_some() { "irq".into() } else { "no_irq".into() });
            match crate::kstat::run_kstat(&case, false) {
                Ok(r) => {
                    a.has_cycles = true;
                    a.cycles.add(r.cycles);
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // The ROR->LSR mutation only kills a case with a live slot.
    if !stored.iter().any(|c| c.states.iter().any(|&s| s != 0)) && !stored.is_empty() {
        let last = stored.len() - 1;
        let mut states = vec![0u8; 48];
        states[1] = 1;
        stored[last] = KstatCase { states, irq_offset: None };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::kstat::run_kstat(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::kstat::run_kstat(c, false), crate::kstat::run_kstat(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("kstat", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

/// Run one slice under its mutation control and capture the shrunk
/// counterexample + 2x replay status (A2-1110). Used for real failures
/// (`mutate=false`) and for the `--force-failure` negative-control mode
/// (`mutate=true`); only the failure path pays the extra runs.
/// One `find_failure` arm per registered slice; the const is generated
/// from the same list, so the completeness test (A2-1202) cannot drift.
macro_rules! find_arms {
    ($($name:literal => $gen:expr, $ty:ty, $run:path;)*) => {
        /// Every registered campaign slice that has a real `find_failure`
        /// arm (A2-1202 completeness gate).
        pub const FIND_FAILURE_SLICES: &[&str] = &[$($name),*];
        fn find_failure_dispatch(
            slice: &str,
            seeds: &[u64],
            cases: u64,
            mutate: bool,
        ) -> Option<FailureRecord> {
            $(if slice == $name {
                return find_one!($gen, $ty, $run, seeds, cases, mutate, slice);
            })*
            None
        }
    };
}

macro_rules! find_one {
    ($gen:expr, $ty:ty, $run:path, $seeds:expr, $cases:expr, $mutate:expr, $slice:expr) => {{
            let captured: Mutex<Vec<(String, serde_json::Value, Option<String>, bool)>> =
                Mutex::new(Vec::new());
            let report_debug: Mutex<Option<String>> = Mutex::new(None);
            let mut failing_seed = *$seeds.first().unwrap_or(&0);
            for &seed in $seeds {
                let cfg = config(&format!("ticket_{}", $slice), seed, $cases);
                let report = check(&cfg, $gen, |case: $ty| {
                    if let Ok(r) = $run(&case, $mutate) {
                        if !r.passed {
                            let sig = r
                                .failure_signature
                                .clone()
                                .unwrap_or_else(|| format!("{}:unknown", $slice));
                            let rep = if captured.lock().unwrap().len() < 8 {
                                let a = $run(&case, $mutate)
                                    .map(|x| (x.passed, x.failure_signature.clone()));
                                let b = $run(&case, $mutate)
                                    .map(|x| (x.passed, x.failure_signature.clone()));
                                matches!((&a, &b), (Ok(x), Ok(y)) if x == y)
                            } else {
                                false
                            };
                            {
                                let mut cap = captured.lock().unwrap();
                                // The list also collects the shrinker's
                                // evaluations; keep the tail so the
                                // minimal counterexample survives while
                                // the memory stays bounded.
                                if cap.len() >= 1024 {
                                    cap.drain(..512);
                                }
                                cap.push((
                                    format!("{case:?}"),
                                    serde_json::to_value(&case).unwrap_or(serde_json::Value::Null),
                                    r.failure_signature.clone(),
                                    rep,
                                ));
                            }
                            // Fail the property for Ephyra: the custom
                            // signature groups candidates, so the shrinker
                            // minimizes within this failure class (A2-1195).
                            ephyra::signature(sig);
                            panic!("{} counterexample", $slice);
                        }
                    }
                });
                if let Some(f) = &report.failure {
                    let mut rd = report_debug.lock().unwrap();
                    if rd.is_none() {
                        *rd = Some(f.counterexample().debug.clone());
                    }
                    failing_seed = seed;
                }
                if report_debug.lock().unwrap().is_some() {
                    break;
                }
            }
            let captured = captured.into_inner().unwrap();
            let debug = report_debug.into_inner().unwrap();
            let pick = captured
                .iter()
                .rev()
                .find(|(d, ..)| Some(d.as_str()) == debug.as_deref())
                .or_else(|| captured.last());
            pick.map(|(d, case, sig, _rep)| {
                // Recompute the 2x replay status on the delivered case: the
                // capture-budget shortcut above only covers the first 8
                // failures, and the picked counterexample may be a later one.
                let replay_identical = serde_json::from_value::<$ty>(case.clone())
                    .ok()
                    .map(|c: $ty| {
                        let a = $run(&c, $mutate)
                            .map(|x| (x.passed, x.failure_signature.clone()));
                        let b = $run(&c, $mutate)
                            .map(|x| (x.passed, x.failure_signature.clone()));
                        matches!((&a, &b), (Ok(x), Ok(y)) if x == y)
                    })
                    .unwrap_or(false);
                FailureRecord {
                    signature: sig.clone(),
                    seed: failing_seed,
                    shrunk_case: case.clone(),
                    shrunk_debug: d.clone(),
                    replay_identical,
                }
            })
        }};
}

find_arms! {
    "copy" => copy_gen(Direction::CopyIn), CopyCase, crate::driver::run_case;
    "bank1" => b1_gen(), B1Case, crate::bank1::run_b1;
    "b1c" => b1c_gen(), B1cCase, crate::b1c::run_b1c;
    "kstat" => kstat_gen(), KstatCase, crate::kstat::run_kstat;
    "diff" => diff_gen(), DiffCase, crate::diff::run_diff;
    "proc" => proc_gen(), ProcCase, crate::proc::run_proc;
    "vfs" => vfs_gen(), VfsCase, crate::vfs::run_vfs;
    "net" => net_gen(), NetCase, crate::net::run_net;
    "ssc" => ssc_gen(), SscCase, crate::ssc::run_ssc;
    "ramworks" => ramworks_gen(), RamworksCase, crate::ramworks::run_ramworks;
    "runlevel" => runlevel_gen(), RunlevelCase, crate::runlevel::run_runlevel;
    "kstat_mask" => kstat_mask_gen(), KstatMaskCase, crate::kstat_mask::run_kstat_mask;
    "doas" => doas_gen(), DoasCase, crate::doas::run_doas;
    "zx02" => zx02_gen(), Zx02Plan, crate::zx02::run_zx02;
    "pkg" => pkg_gen(), PkgCase, crate::pkg::run_pkg;
    "perf" => perf_gen(), PerfCase, crate::perf::run_perf;
    "nfscp_xdr" => nfscp_xdr_gen(), NfsCase, crate::nfscp_xdr::run_nfscp_xdr_clean;
    "msh_redir" => msh_redir_gen(), MshCase, crate::msh_redir::run_msh_redir_clean;
    "prodoscp_fatcp" => prodoscp_fatcp_gen(), DfsCase, crate::prodoscp_fatcp::run_prodoscp_fatcp_clean;
    "nfscp" => nfscp_flow_gen(), NfsFlowCase, crate::nfscp::run_nfscp_flow_clean;
    "chime_ay" => chime_ay_gen(), ChimeAyCase, crate::chime_ay::run_chime_ay_clean;
    "sched" => sched_gen(), SchedCase, crate::sched::run_sched;
    "comp" => comp_gen(), CompCase, crate::comp::run_comp;
    "a2minix_populate" => a2minix_populate_gen(), AmnCase, crate::a2minix_populate::run_amn_clean;
    "bc_zpage" => bcz_gen(), BczCase, crate::bc_zpage::run_bcz_clean;
    "a2minix_diff" => a2minix_populate_gen(), AmnCase, crate::a2minix_populate::run_amn_diff_clean;
    "waitcore_childcount" => wcc_gen(), WccCase, crate::waitcore::run_wcc_clean;
    "httpd_guestbook" => httpd_gen(), HttpdCase, crate::httpd_guestbook::run_httpd_clean;
    "dirty_mount_fsck" => dmf_gen(), DmfCase, crate::dmf::run_dmf_clean;
    "fd_bitmap" => fd_gen(), FdCase, crate::fd_bitmap::run_fd_clean;
    "dirty_cycle" => dc_gen(), DcCase, crate::dirty_cycle::run_dc_clean;
    "a2boot_select" => ab_gen(), AbCase, crate::a2boot_select::run_ab_clean;
    "svc_inetd_auto" => sia_gen(), SiaCase, crate::svc_inetd_auto::run_sia_clean;
    "cb_pool_geom" => cb_gen(), CbCase, crate::cb_pool_geom::run_cb_clean;
    "a2xterm_cr_font" => axf_gen(), AxfCase, crate::a2xterm_cr_font::run_axf_clean;
    "lsslot_via_probe" => lvp_gen(), LvpCase, crate::lsslot_via_probe::run_lvp_clean;
    "ping_telnet_guard" => ptg_gen(), PtgCase, crate::ping_telnet_guard::run_ptg_clean;
    "ed_dirty_write" => edw_gen(), EdwCase, crate::ed_dirty_write::run_edw_clean;
    "getty_ssc_irq" => gir_gen(), GirCase, crate::getty_ssc_irq::run_gir_clean;
    "tmpfs_dispatch_ops" => tdo_gen(), TdoCase, crate::tmpfs_dispatch_ops::run_tdo_clean;
    "telnet_iac_codec" => tio_gen(), TioCase, crate::telnet_iac_codec::run_tio_clean;
    "inetd_conf_parse" => icp_gen(), IcpCase, crate::inetd_conf_parse::run_icp_clean;
    "getty_service_irq" => gia_gen(), GiaCase, crate::getty_service_irq::run_gia_clean;
    "rc_conf_parse" => rcp_gen(), RcpCase, crate::rc_conf_parse::run_rcp_clean;
    "httpd_core_parse" => hcp_gen(), HcpCase, crate::httpd_core_parse::run_hcp_clean;
    "telnet_iac_proto" => tip_gen(), TipCase, crate::telnet_iac_proto::run_tip_clean;
    "pwdb_pwhash" => pwdb_gen(), PwdbCase, crate::pwdb_pwhash::run_pwdb_clean;
    "spflash_core" => spf_gen(), SpfCase, crate::spflash_core::run_spf_clean;
    "inetd_telnet_text" => itt_gen(), IttCase, crate::inetd_telnet_text::run_itt_clean;
    "bye_unit_handoff" => buh_gen(), BuhCase, crate::bye_unit_handoff::run_buh_clean;
    "idle_t1_rearm" => itr_gen(), ItrCase, crate::idle_t1_rearm::run_itr_clean;
    "a2bench_boot" => bb_gen(), BbCase, crate::a2bench_boot::run_bb_clean;
    "bye_root_handoff" => brh_gen(), BrhCase, crate::bye_root_handoff::run_brh_clean;
    "ssc_hold_tx_dirty" => sht_gen(), ShtCase, crate::ssc_hold_tx_dirty::run_sht_clean;
    "a2benchctl_wire" => abw_gen(), AbwCase, crate::a2benchctl_wire::run_abw_clean;
    "a2boot_auto_select" => bas_gen(), BasCase, crate::a2boot_auto_select::run_bas_clean;
    "ksock_udp_reply" => kur_gen(), KurCase, crate::ksock_udp_reply::run_kur_clean;
    "ksock_udp_mailbox" => kum_gen(), KumCase, crate::ksock_udp_mailbox::run_kum_clean;
    "a2boot_c010_uname" => acu_gen(), AcuCase, crate::a2boot_c010_uname::run_acu_clean;
    "msh_line_edit" => mle_gen(), MleCase, crate::msh_line_edit::run_mle_clean;
    "userdb_core" => udb_gen(), UdbCase, crate::userdb_core::run_udb_clean;
    "spflash_direct_root" => sdr_gen(), SdrCase, crate::spflash_direct_root::run_sdr_clean;
    "a2bench_by_handoff" => abh_gen(), AbhCase, crate::a2bench_by_handoff::run_abh_clean;
    "a2boot_c010_release" => acr_gen(), AcrCase, crate::a2boot_c010_release::run_acr_clean;
    "bye_unit_chainboot" => buc_gen(), BucCase, crate::bye_unit_chainboot::run_buc_clean;
    "spflash_kernel_root" => skr_gen(), SkrCase, crate::spflash_kernel_root::run_skr_clean;
    "cogsbench_math_framing" => cbm_gen(), CbmCase, crate::cogsbench_math_framing::run_cbm_clean;
    "cogsctl_framing" => ccf_gen(), CcfCase, crate::cogsctl_framing::run_ccf_clean;
    "cogs_timesync_rtc" => ct_gen(), CtCase, crate::cogs_timesync_rtc::run_ct_clean;
    "a2hud_progress" => ahp_gen(), AhpCase, crate::a2hud_progress::run_ahp_clean;
    "cogs_drv_fifo" => cdf_gen(), CdfCase, crate::cogs_drv_fifo::run_cdf_clean;
    "lsslot_hw_ids" => lhi_gen(), LhiCase, crate::lsslot_hw_ids::run_lhi_clean;
    "maux_resolve_route" => mrr_gen(), MrrCase, crate::maux_resolve_route::run_mrr_clean;
    "cogs_async_fetch" => caf_gen(), CafCase, crate::cogs_async_fetch::run_caf_clean;
    "cogs_offload_callers" => co_gen(), CoCase, crate::cogs_offload_callers::run_co_clean;
    "pty_a2xterm_poll" => pt_gen(), PtCase, crate::pty_a2xterm_poll::run_pt_clean;
    "cogs_aq_once_lease" => ca_gen(), CaCase, crate::cogs_aq_once_lease::run_ca_clean;
    "cogs_hash_pkg_manifest" => hp_gen(), HpCase, crate::cogs_hash_pkg_manifest::run_hp_clean;
    "ls_shellsort_readdir" => ls_gen(), LsCase, crate::ls_shellsort_readdir::run_ls_clean;
    "cogs_resolve_fallthrough" => rf_gen(), RfCase, crate::cogs_resolve_fallthrough::run_rf_clean;
    "cogs_phasec_stepb_contract" => ps_gen(), PsCase, crate::cogs_phasec_stepb_contract::run_ps_clean;
    "bench_cmd_audit_contract" => bc_gen(), BcCase, crate::bench_cmd_audit_contract::run_bc_clean;
    "vfs_mount_fallback" => vf_gen(), VfCase, crate::vfs_mount_fallback::run_vf_clean;
    "verbose_boot_rc_conf" => vb_gen(), VbCase, crate::verbose_boot_rc_conf::run_vb_clean;
    "a2xterm_mock_x11_spans" => xm_gen(), XmCase, crate::a2xterm_mock_x11_spans::run_xm_clean;
    "ansi_color_remote" => anc_gen(), AncCase, crate::ansi_color_remote::run_anc_clean;
    "top_coproc_panel" => tpc_gen(), TpcCase, crate::top_coproc_panel::run_tpc_clean;
    "wozix_ssh_bridge" => wsb_gen(), WsbCase, crate::wozix_ssh_bridge::run_wsb_clean;
    "crtblank_screensaver" => crt_gen(), CrtCase, crate::crtblank_screensaver::run_crt_clean;
    "lsslot_cleanroom_sigs" => lsc_gen(), LscCase, crate::lsslot_cleanroom_sigs::run_lsc_clean;
    "crtblank_color_gate" => cbg_gen(), CbgCase, crate::crtblank_color_gate::run_cbg_clean;
    "a2xterm_sgr_lc_overlay" => asl_gen(), AslCase, crate::a2xterm_sgr_lc_overlay::run_asl_clean;
    "dead_code_trampolines" => dct_gen(), DctCase, crate::dead_code_trampolines::run_dct_clean;
    "rc3_p0_fixes" => rc3_gen(), Rc3Case, crate::rc3_p0_fixes::run_rc3_clean;
    "crt_auto_blank_contract" => cab_gen(), CabCase, crate::crt_auto_blank::run_cab_clean;
    "cogs_xport_lifetime_contract" => xt_gen(), XtCase, crate::cogs_xport_lifetime::run_xt_clean;
    "oft_tag_ksock_pty_contract" => ot_gen(), OtCase, crate::oft_tag_ksock_pty::run_ot_clean;
    "cogs_xport_lifetime_harness_contract" => hn_gen(), HnCase, crate::cogs_xport_lifetime_harness::run_hn_clean;
    "crt_auto_blank_wake_contract" => cw_gen(), CwCase, crate::crt_auto_blank_wake::run_cw_clean;
    "pty_sync_ptmp_contract" => psp_gen(), PspCase, crate::pty_sync_ptmp::run_psp_clean;
    "ptmp_clobber_guard_contract" => pcg_gen(), PcgCase, crate::ptmp_clobber_guard::run_pcg_clean;
    "oft_tags_and_poll_gate_contract" => otp_gen(), OtpCase, crate::oft_tags_poll_gate::run_otp_clean;
    "inetd_disconnect_relisten_contract" => idr_gen(), IdrCase, crate::inetd_disconnect_relisten::run_idr_clean;
    "a2prof_folded_and_buildvcs_contract" => afb_gen(), AfbCase, crate::a2prof_folded_buildvcs::run_afb_clean;
    "pty_open_exclusivity_contract" => poe_gen(), PoeCase, crate::pty_open_exclusivity::run_poe_clean;
    "inetd_multisession_and_pty_audit_contract" => ima_gen(), ImaCase, crate::inetd_multisession_pty_audit::run_ima_clean;
    "bulkio_page_bound_and_bench_contract" => bpb_gen(), BpbCase, crate::bulkio_page_bound::run_bpb_clean;
    "msh_fork_lc_reload_and_stage_runner_contract" => mfr_gen(), MfrCase, crate::msh_fork_lc_reload::run_mfr_clean;
    "pty_open_exclusivity_and_inetd_reaccept_contract" => per_gen(), PerCase, crate::pty_exclusivity_reaccept::run_per_clean;
    "mshwrap_poll_16bit_clamp_contract" => msp_gen(), MspCase, crate::mshwrap_poll_clamp::run_msp_clean;
    "a2mux_core_state_contract" => amx_gen(), AmxCase, crate::a2mux_core_state::run_amx_clean;
    "wpu_rp2350_bsp_contract" => wsp_gen(), WspCase, crate::wpu_rp2350_bsp_contract::run_wsp_clean;
    "wpu_fpga_bus_trace_contract" => wfb_gen(), WfbCase, crate::wpu_fpga_bus_trace_contract::run_wfb_clean;
    "wpu_offload_runtime_contract" => wrt_gen(), WrtCase, crate::wpu_offload_runtime_contract::run_wrt_clean;
    "maux_rescue_image_contract" => mri_gen(), MriCase, crate::maux_rescue_image_contract::run_mri_clean;
    "wpuasm_and_wpuctl_file_offload_contract" => wao_gen(), WaoCase, crate::wpuasm_wpuctl_file_offload::run_wao_clean;
    "pdos_neg_cache_contract" => pnc_gen(), PncCase, crate::pdos_neg_cache::run_pnc_clean;
    "a2mux_phase2_detach_reattach_contract" => am2_gen(), Am2Case, crate::a2mux_phase2_detach_reattach::run_am2_clean;
    "wpu_runtime_verifier_contract" => wrv_gen(), WrvCase, crate::wpu_runtime_verifier::run_wrv_clean;
    "wpu_trace_wsp_and_wpuctl_contract" => wtw_gen(), WtwCase, crate::wpu_trace_wsp_and_wpuctl::run_wtw_clean;
    "wpu_pack_and_slots_contract" => wps_gen(), WpsCase, crate::wpu_pack_and_slots::run_wps_clean;
    "wpu_multiframe_exec_contract" => wmx_gen(), WmxCase, crate::wpu_multiframe_exec::run_wmx_clean;
    "a2mux_phase34_lifecycle_and_geom_contract" => am4_gen(), Am4Case, crate::a2mux_phase34_lifecycle_and_geom::run_am4_clean;
    "wpu_exec_read_4k_output_contract" => wxr_gen(), WxrCase, crate::wpu_exec_read_4k_output::run_wxr_clean;
    "a2mux_phase5_lc_reload_and_margin_contract" => am5_gen(), Am5Case, crate::a2mux_phase5_lc_reload_and_margin::run_am5_clean;
    "w5100_ipraw_icmp_ping_contract" => pic_gen(), PicCase, crate::w5100_ipraw_icmp_ping::run_pic_clean;
    "wpu_rle_4k_staged_exec_contract" => rle_gen(), RleCase, crate::wpu_rle_4k_staged_exec::run_rle_clean;
    "maux_resolve_clients_contract" => mrs_gen(), MRSCase, crate::maux_resolve_clients::run_mrs_clean;
    "mshwrap_test_t_sigint_contract" => mst_gen(), MSTCase, crate::mshwrap_test_t_sigint::run_mst_clean;    "userland_polish_contract" => urp_gen(), URPCase, crate::userland_polish::run_urp_clean;
    "process_nice_contract" => nic_gen(), NicCase, crate::process_nice::run_pnc_clean;
    "timezone_parser_and_consumers_contract" => tzn_gen(), TzCase, crate::timezone_consumers::run_tzn_clean;
    "coproc_offload_hotspot_map_contract" => hsm_gen(), HsmCase, crate::coproc_hotspot::run_hsm_clean;
    "time_cmd_and_offload_switch_contract" => tsw_gen(), TsCase, crate::time_offload::run_tsw_clean;
    "wpu_mmio_and_svc_offload_contract" => wsv_gen(), WsvCase, crate::wpu_services::run_wsv_clean;
    "wpu_pqc_uov_verify_contract" => uv_gen(), UvCase, crate::uov_verify_client::run_uv_clean;
    "wpu_e2e_predictive_offload_contract" => e2e_gen(), E2eCase, crate::wpu_e2e_bridge::run_e2e_clean;
    "wpu_shake_uov_contract" => wsu_gen(), WsuCase, crate::wpu_shake_uov::run_wsu_clean;
    "a2fpga_reducer_rtl_contract" => afr_gen(), AfrCase, crate::a2fpga_reducer_rtl::run_afr_clean;
    "wpu_bus_snoop_coherence_contract" => wbc_gen(), WbcCase, crate::wpu_bus_coherence::run_wbc_clean;
    "bank1_pty_busy_refusal_contract" => bpr_gen(), BprCase, crate::bank1_pty_busy::run_bpr_clean;
    "fpga_crc_seed_streaming_contract" => fcs_gen(), FcsCase, crate::fpga_crc_seed::run_fcs_clean;
    "wpu_wpupred_multibank_contract" => wpm_gen(), WpmCase, crate::wpupred_multibank::run_wpm_clean;
    "fpga_multilane_reducer_contract" => mlr_gen(), MlrCase, crate::fpga_multilane::run_mlr_clean;
    "wpu_multiwindow_prefetch_contract" => mwp_gen(), MwpCase, crate::multiwindow_prefetch::run_mwp_clean;
    "drive4_master_fold_contract" => d4f_gen(), D4fCase, crate::drive4_fold::run_d4f_clean;
    "harness_failfast_and_a2xterm_scorer_contract" => hfs_gen(), HfsCase, crate::harness_scorer::run_hfs_clean;
    "userland_cycle_opt_waves12_contract" => cwo_gen(), CwoCase, crate::cycle_waves::run_cwo_clean;
    "tinyfmt_wave9_headroom_contract" => tw9_gen(), Tw9Case, crate::tinyfmt_wave9::run_tw9_clean;
    "direct_pty_console_busy_contract" => dpc_gen(), DpcCase, crate::direct_pty_console::run_dpc_clean;
    "tinyfmt_wave10_headroom_contract" => twn_gen(), TwnCase, crate::tinyfmt_wave10::run_twn_clean;
    "cycle_opt_service_sysmon_top_contract" => cst_gen(), CstCase, crate::cycle_service_top::run_cst_clean;
    "cycle_opt_ed_and_lc_bench_contract" => elb_gen(), ElbCase, crate::ed_lc_bench::run_elb_clean;
    "pty_pair0_isolation_contract" => pi0_gen(), Pi0Case, crate::pty_pair0::run_pi0_clean;
    "headroom_tinyfmt_net_wave11_contract" => hnw_gen(), HnwCase, crate::tinyfmt_net_wave11::run_hnw_clean;
    "guest_fopen_raw_io_contract" => gfr_gen(), GfrCase, crate::guest_fopen_raw::run_gfr_clean;
    "headroom_wave13_tui_sscstat_contract" => w13_gen(), W13Case, crate::wave13_tui_sscstat::run_w13_clean;
    "headroom_wave14_base64_cp_contract" => w14_gen(), W14Case, crate::wave14_base64cp::run_w14_clean;
    "headroom_wave15_jq_cron_w5100_contract" => w15_gen(), W15Case, crate::wave15_jq_cron::run_w15_clean;
    "headroom_wave16_cogs_spflash_blkbench_contract" => w16_gen(), W16Case, crate::wave16_cogs_spflash::run_w16_clean;
    "msh_prefix_env_export_contract" => mpe_gen(), MpeCase, crate::msh_prefix_env::run_mpe_clean;
    "headroom_wave17_oz_recipe_sweep_contract" => w17_gen(), W17Case, crate::wave17_oz_sweep::run_w17_clean;
    "msh_bigscript_4k_buffer_contract" => bs4_gen(), Bs4Case, crate::msh_bigscript::run_bs4_clean;
    "msh_unified_headroom_prefix_contract" => muh_gen(), MuhCase, crate::msh_unified::run_muh_clean;
    "stream_tools_cmp_strings_comm_cycle_contract" => stc_gen(), StcCase, crate::stream_tools::run_stc_clean;
    "service_heap_guard_and_reclaim_contract" => shg_gen(), ShgCase, crate::service_heap::run_shg_clean;
    "native_sbase_text_tools_cycle_contract" => nst_gen(), NstCase, crate::native_text_tools::run_nst_clean;
    "jq_raw_io_no_stdio_contract" => jqr_gen(), JqrCase, crate::jq_raw_io::run_jqr_clean;
    "maux_fd3_text_decode_contract" => fd3_gen(), Fd3Case, crate::maux_fd3_decode::run_fd3_clean;
    "kernel_headroom_patch0056_deadcode_contract" => kd6_gen(), Kd6Case, crate::kernel_headroom::run_kd6_clean;
    "awk_stack_guard_and_text_decode_contract" => awg_gen(), AwgCase, crate::awk_stack_guard::run_awg_clean;
    "hostname_woz0_and_uname_contract" => hzc_gen(), HzcCase, crate::hostname_woz0::run_hzc_clean;
    "tar_fsck_pkill_cycle_opt_contract" => tfp_gen(), TfpCase, crate::tar_fsck_pkill_cycle_opt::run_tfp_clean;
    "woz0_ps1_profile_contract" => psc_gen(), PscCase, crate::woz0_ps1_profile::run_psc_clean;
    "wpu_output_ceiling_isolation_contract" => woc_gen(), WocCase, crate::wpu_output_ceiling_isolation::run_woc_clean;
    "wpu_slot_addr_abi_contract" => wsa_gen(), WsaCase, crate::wpu_slot_addr_abi::run_wsa_clean;
    "fpga_rw_polarity_observability_contract" => frp_gen(), FrpCase, crate::fpga_rw_polarity_observability::run_frp_clean;
    "wpu_output_ceiling_boundary_isolation_contract" => wob_gen(), WobCase, crate::wpu_output_ceiling_boundary::run_wob_clean;
    "cogs_ab_scorer_manifest_contract" => abm_gen(), AbmCase, crate::cogs_ab_scorer_manifest::run_abm_clean;
    "fpga_observability_polarity_contract" => fop_gen(), FopCase, crate::fpga_observability_polarity::run_fop_clean;
    "cogs_sha256_frame_cap_contract" => csf_gen(), CsfCase, crate::cogs_sha256_frame_cap::run_csf_clean;
    "ls_multicol_fast_stat_contract" => lmc_gen(), LmcCase, crate::ls_multicol_fast_stat::run_lmc_clean;
    "predictor_masked_replay_contract" => pmr_gen(), PmrCase, crate::predictor_masked_replay::run_pmr_clean;
    "msh_prefix_env_assignment_contract" => mpa_gen(), MpaCase, crate::msh_prefix_env_assignment::run_mpa_clean;
    "lsx_recursive_slice_contract" => lxr_gen(), LxrCase, crate::lsx_recursive_slice::run_lxr_clean;
    "wpu_cdc_frame_link_contract" => cdc_gen(), CdcCase, crate::wpu_cdc_frame_link::run_cdc_clean;
    "predictor_prime_eval_split_contract" => pes_gen(), PesCase, crate::predictor_prime_eval_split::run_pes_clean;
    "dirent_boundary_roundtrip" => dbr_gen(), DbrCase, crate::dirent_boundary_roundtrip::run_dbr_clean;
    "msh_edfix_staging_safety" => mes_gen(), MesCase, crate::msh_edfix_staging_safety::run_mes_clean;
    "find_cmd_path_bound" => fcp_gen(), FcpCase, crate::find_cmd_path_bound::run_fcp_clean;
    "dirty_mem_process_contract" => dmp_gen(), DmpCase, crate::dirty_mem_process_contract::run_dmp_clean;
    "pd_stat_contract" => pds_gen(), PdsCase, crate::pd_stat::run_pds_clean;
    "msh_cmd_pos_reserved" => mcp_gen(), McpCase, crate::msh_cmd_pos_reserved::run_mcp_clean;
    "direct_drv_stride" => dds_gen(), DdsCase, crate::direct_drv_stride::run_dds_clean;
    "timeout_nap_and_vfs_mode" => tnv_gen(), TnvCase, crate::timeout_nap_and_vfs_mode::run_tnv_clean;
    "find_wide_dirent_readdirw" => fwd_gen(), FwdCase, crate::find_wide_dirent_readdirw::run_fwd_clean;
    "msh_cmd_pos_word_boundary" => mcb_gen(), McbCase, crate::msh_cmd_pos_word_boundary::run_mcb_clean;
}

/// Run one slice under its mutation control and capture the shrunk
/// counterexample + 2x replay status (A2-1110). Used for real failures
/// (`mutate=false`) and for the `--force-failure` negative-control mode
/// (`mutate=true`); only the failure path pays the extra runs.
pub fn find_failure(slice: &str, seeds: &[u64], cases: u64, mutate: bool) -> Option<FailureRecord> {
    find_failure_dispatch(slice, seeds, cases, mutate)
}

/// The registered campaign slice names, in run order (A2-1202).
pub fn registered_slice_names() -> Vec<&'static str> {
    SLICES.iter().map(|(n, _)| *n).collect()
}

fn run_comp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    // Each case compiles host gcc + LLVM-MOS (+ mutated MOS), so the
    // slice keeps its own small cap even at the discovery tier (one
    // case, one seed, under the CI profile, A2-1206).
    let seeds = profile().comp_seeds(seeds);
    let budget = profile().comp_cases_per_seed(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CompCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_comp", seed, budget), comp_gen(), |case: CompCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(len_bucket(case.body.len() as u64));
            a.coverage.insert(if case.has_wide_op() { "wide_op".into() } else { "narrow".into() });
            for f in comp_features(&case) {
                a.coverage.insert(format!("feat_{f}"));
            }
            match crate::comp::run_comp(&case, false) {
                Ok(r) => {
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let stored = stored.into_inner().unwrap();
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::comp::run_comp(c, true) {
            if !r.passed && r.checks.mutation_bites {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (crate::comp::run_comp(c, false), crate::comp::run_comp(c, false)) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    let mut report = finish("comp", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None);
    report.cases_per_seed = budget;
    report
}

fn run_sched_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<SchedCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_sched", seed, per_seed), sched_gen(), |case: SchedCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(len_bucket(case.ops.len() as u64));
            a.coverage.insert(if case.ops.iter().any(|o| matches!(o, crate::case::SchedOp::Spawn { .. })) { "spawn".into() } else { "no_spawn".into() });
            a.coverage.insert(if case.ops.iter().any(|o| matches!(o, crate::case::SchedOp::Pipe { .. })) { "pipe".into() } else { "no_pipe".into() });
            a.coverage.insert(if case.ops.iter().any(|o| matches!(o, crate::case::SchedOp::Dup { .. })) { "dup".into() } else { "no_dup".into() });
            a.coverage.insert(if case.ops.iter().any(|o| matches!(o, crate::case::SchedOp::Dup2 { .. })) { "dup2".into() } else { "no_dup2".into() });
            a.coverage.insert(if case.ops.iter().any(|o| matches!(o, crate::case::SchedOp::Poll { .. })) { "poll".into() } else { "no_poll".into() });
            a.coverage.insert(if case.ops.iter().any(|o| matches!(o, crate::case::SchedOp::WaitAny)) { "waitany".into() } else { "no_waitany".into() });
            a.coverage.insert(if case.ops.iter().any(|o| matches!(o, crate::case::SchedOp::Write { nb: true, .. } | crate::case::SchedOp::Read { nb: true, .. })) { "nonblock".into() } else { "blocking".into() });
            match crate::sched::run_sched(&case, false) {
                Ok(r) => {
                    a.has_cycles = false;
                    if r.passed { a.passed += 1 } else { a.failed += 1 }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // The mutation only bites cases with a spawned+waited child or a
    // full/empty non-blocking end; pin one such stored case.
    if !stored.is_empty() {
        stored[0] = SchedCase {
            ops: vec![
                crate::case::SchedOp::Spawn { child: 0, code: 7 },
                crate::case::SchedOp::Wait { child: 0 },
                crate::case::SchedOp::WaitAny,
                crate::case::SchedOp::Pipe { cap: 1 },
                crate::case::SchedOp::Write { fd: 4, byte: 1, nb: false },
                crate::case::SchedOp::Write { fd: 4, byte: 2, nb: true },
                crate::case::SchedOp::Dup { fd: 4 },
                crate::case::SchedOp::Dup2 { from: 3, to: 5 },
                crate::case::SchedOp::Write { fd: 4, byte: 9, nb: false },
                crate::case::SchedOp::Read { fd: 3, nb: false },
                crate::case::SchedOp::Close { fd: 3 },
                crate::case::SchedOp::Read { fd: 5, nb: true },
                crate::case::SchedOp::Poll { fd: 4 },
                crate::case::SchedOp::Poll { fd: 5 },
            ],
        };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::sched::run_sched(c, true) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::sched::run_sched(c, false),
            crate::sched::run_sched(c, false),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("sched", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn pinned_nfs_case(op: NfsOp, replies: Vec<NfsReply>) -> NfsCase {
    NfsCase {
        op,
        auth: false,
        fh: vec![0x5a; 32],
        name: "a".into(),
        dir: "/e".into(),
        prog: 100005,
        vers: 1,
        port: 2049,
        offset: 0,
        data: Vec::new(),
        read_count: 8,
        replies,
    }
}

fn run_nfscp_xdr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<NfsCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_nfscp_xdr", seed, per_seed), nfscp_xdr_gen(), |case: NfsCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(case.op.name().into());
            a.coverage.insert(if case.auth { "auth_unix".into() } else { "auth_null".into() });
            a.coverage.insert(format!("replies_{}", case.replies.len()));
            for r in &case.replies {
                let tag = match r {
                    NfsReply::Valid => "valid",
                    NfsReply::NfsErr { .. } => "nfs_err",
                    NfsReply::Stale => "stale",
                    NfsReply::Denied => "denied",
                    NfsReply::AcceptErr { .. } => "accept_err",
                    NfsReply::BadVerifier => "bad_verifier",
                    NfsReply::Trunc { .. } => "truncated",
                    NfsReply::Garbage { .. } => "garbage",
                    NfsReply::Oversize => "oversize",
                    NfsReply::ShortData { .. } => "short_data",
                    NfsReply::Silent => "silent",
                };
                a.coverage.insert(tag.into());
            }
            match crate::nfscp_xdr::run_nfscp_xdr(&case, crate::nfscp_xdr::NfsMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // One guaranteed witness per mutation so the kill probe is never
    // vacuous: stale-first portmap (xid check) and short READ (clamp).
    stored.insert(0, pinned_nfs_case(NfsOp::Portmap, vec![NfsReply::Stale, NfsReply::Valid]));
    stored.insert(1, pinned_nfs_case(NfsOp::Read, vec![NfsReply::ShortData { count: 8 }]));
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    let (mut xid_kill, mut trunc_kill) = (false, false);
    for c in &stored {
        kill.attempts += 1;
        if !xid_kill {
            if let Ok(r) = crate::nfscp_xdr::run_nfscp_xdr(c, crate::nfscp_xdr::NfsMut::Xid) {
                if !r.passed {
                    xid_kill = true;
                    if kill.signature.is_none() {
                        kill.signature = r.failure_signature.clone();
                    }
                }
            }
        }
        if !trunc_kill {
            if let Ok(r) = crate::nfscp_xdr::run_nfscp_xdr(c, crate::nfscp_xdr::NfsMut::Trunc) {
                if !r.passed {
                    trunc_kill = true;
                    if kill.signature.is_none() {
                        kill.signature = r.failure_signature.clone();
                    }
                }
            }
        }
        if xid_kill && trunc_kill {
            break;
        }
    }
    kill.killed = xid_kill && trunc_kill;
    let replay = match stored.first() {
        Some(c) => match (
            crate::nfscp_xdr::run_nfscp_xdr(c, crate::nfscp_xdr::NfsMut::Clean),
            crate::nfscp_xdr::run_nfscp_xdr(c, crate::nfscp_xdr::NfsMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("nfscp_xdr", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_msh_redir_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MshCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_msh_redir", seed, per_seed), msh_redir_gen(), |case: MshCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(format!("redirs_{}", case.redirs.len()));
            if case.out_fd >= 0 {
                a.coverage.insert("pipeline_out_fd".into());
            }
            for r in &case.redirs {
                let tag = match r {
                    MshRedir::In { .. } => "in",
                    MshRedir::Out { append: false, .. } => "out",
                    MshRedir::Out { append: true, .. } => "append",
                    MshRedir::FdOut { append: false, .. } => "fdout",
                    MshRedir::FdOut { append: true, .. } => "fdappend",
                    MshRedir::Dup { .. } => "dup",
                    MshRedir::DupIn { .. } => "dupin",
                    MshRedir::Close { .. } => "close",
                };
                a.coverage.insert(tag.into());
            }
            match crate::msh_redir::run_msh_redir(&case, crate::msh_redir::MshMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the fd_cmap mutation: the A2-1158 shape.
    stored.insert(
        0,
        MshCase {
            redirs: vec![MshRedir::Out { file: 0, append: true }, MshRedir::Dup { fd: 2, src: 1 }],
            out_fd: -1,
        },
    );
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::msh_redir::run_msh_redir(c, crate::msh_redir::MshMut::NoCmap) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::msh_redir::run_msh_redir(c, crate::msh_redir::MshMut::Clean),
            crate::msh_redir::run_msh_redir(c, crate::msh_redir::MshMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("msh_redir", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_prodoscp_fatcp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<DfsCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_prodoscp_fatcp", seed, profile().cases(per_seed)), prodoscp_fatcp_gen(), |case: DfsCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(case.kind.tool().into());
            a.coverage.insert(match case.op {
                DfsOp::Cat => "cat".into(),
                DfsOp::Ls => "ls".into(),
            });
            a.coverage.insert(match &case.fault {
                None => "clean".into(),
                Some(DfsFault::TruncateSectors { .. }) => "truncate".into(),
                Some(DfsFault::ByteFlip { .. }) => "byte_flip".into(),
                Some(DfsFault::FatCycle { .. }) => "fat_cycle".into(),
                Some(DfsFault::FatOob { .. }) => "fat_oob".into(),
                Some(DfsFault::FatEarlyEoc { .. }) => "fat_eoc".into(),
                Some(DfsFault::BpbByte { .. }) => "bpb_byte".into(),
                Some(DfsFault::ProdosDirLoop { .. }) => "prodos_dir_loop".into(),
                Some(DfsFault::ProdosBadHeader) => "prodos_bad_header".into(),
                Some(DfsFault::ProdosIndexOob { .. }) => "prodos_index_oob".into(),
            });
            a.coverage.insert(format!(
                "bytes_{}",
                match case.files.iter().map(|f| f.data.len()).sum::<usize>() {
                    0 => "0",
                    1..=512 => "1",
                    513..=4096 => "2",
                    _ => "3",
                }
            ));
            match crate::prodoscp_fatcp::run_prodoscp_fatcp(&case, crate::prodoscp_fatcp::DfsMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // One guaranteed witness per mutation (the killers need a directory walk
    // for the step guard and a multi-cluster file for the bounds check).
    stored.insert(
        0,
        DfsCase {
            kind: DfsKind::Prodos,
            op: DfsOp::Ls,
            path: String::new(),
            files: vec![DfsFile::file("A.TXT", b"a".to_vec())],
            fault: Some(DfsFault::ProdosDirLoop { dir: 0 }),
        },
    );
    stored.insert(
        1,
        DfsCase {
            kind: DfsKind::Fat16,
            op: DfsOp::Cat,
            path: "DATA.BIN".into(),
            files: vec![DfsFile::file("DATA.BIN", (0..600u32).map(|i| (i % 251) as u8).collect())],
            fault: Some(DfsFault::FatOob { chain: 0, target: 4113 }),
        },
    );
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    let (mut prodos_kill, mut fat_kill) = (false, false);
    for c in &stored {
        kill.attempts += 1;
        if !prodos_kill {
            if let Ok(r) = crate::prodoscp_fatcp::run_prodoscp_fatcp(c, crate::prodoscp_fatcp::DfsMut::ProdosNoSteps) {
                if !r.passed {
                    prodos_kill = true;
                    if kill.signature.is_none() {
                        kill.signature = r.failure_signature.clone();
                    }
                }
            }
        }
        if !fat_kill {
            if let Ok(r) = crate::prodoscp_fatcp::run_prodoscp_fatcp(c, crate::prodoscp_fatcp::DfsMut::FatNoBounds) {
                if !r.passed {
                    fat_kill = true;
                    if kill.signature.is_none() {
                        kill.signature = r.failure_signature.clone();
                    }
                }
            }
        }
        if prodos_kill && fat_kill {
            break;
        }
    }
    kill.killed = prodos_kill && fat_kill;
    let replay = match stored.first() {
        Some(c) => match (
            crate::prodoscp_fatcp::run_prodoscp_fatcp(c, crate::prodoscp_fatcp::DfsMut::Clean),
            crate::prodoscp_fatcp::run_prodoscp_fatcp(c, crate::prodoscp_fatcp::DfsMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("prodoscp_fatcp", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_nfscp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<NfsFlowCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_nfscp", seed, per_seed), nfscp_flow_gen(), |case: NfsFlowCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(match case.cmd {
                NfsCmd::Ls => "ls".into(),
                NfsCmd::Cat => "cat".into(),
                NfsCmd::Get => "get".into(),
                NfsCmd::Put => "put".into(),
            });
            a.coverage.insert(if case.use_pmap { "pmap".into() } else { "direct".into() });
            a.coverage.insert(match &case.fault {
                None => "clean".into(),
                Some(NfsFault::Stale { .. }) => "stale".into(),
                Some(NfsFault::Trunc { .. }) => "trunc".into(),
                Some(NfsFault::NfsErr { .. }) => "nfs_err".into(),
                Some(NfsFault::AcceptErr { .. }) => "accept_err".into(),
                Some(NfsFault::Denied { .. }) => "denied".into(),
                Some(NfsFault::Short { .. }) => "short".into(),
                Some(NfsFault::ReadCount { .. }) => "read_count".into(),
                Some(NfsFault::ReaddirCycle) => "readdir_cycle".into(),
                Some(NfsFault::ReaddirTrunc) => "readdir_trunc".into(),
                Some(NfsFault::ReaddirNoEof) => "readdir_noeof".into(),
                Some(NfsFault::ReaddirCap) => "readdir_cap".into(),
                Some(NfsFault::Drop { .. }) => "drop".into(),
                Some(NfsFault::MountErr { .. }) => "mount_err".into(),
            });
            a.coverage.insert(format!("page_{}", case.readdir_page));
            a.coverage.insert(format!(
                "bytes_{}",
                match case.files.iter().map(|f| f.data.len()).sum::<usize>() {
                    0 => "0",
                    1..=512 => "1",
                    513..=2048 => "2",
                    _ => "3",
                }
            ));
            match crate::nfscp::run_nfscp_flow(&case, crate::nfscp::NfsMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // One guaranteed witness per mutation: a stale READ (xid check) and a
    // short READ count (length check).
    stored.insert(
        0,
        NfsFlowCase {
            cmd: NfsCmd::Cat,
            path: "A.TXT".into(),
            local: Vec::new(),
            files: vec![crate::case::NfsBlob { path: "A.TXT".into(), data: (0..600u32).map(|i| (i % 251) as u8).collect() }],
            fault: Some(NfsFault::Stale { proc: NfsProc::Read }),
            readdir_page: 0,
            use_pmap: false,
        },
    );
    stored.insert(
        1,
        NfsFlowCase {
            cmd: NfsCmd::Cat,
            path: "A.TXT".into(),
            local: Vec::new(),
            files: vec![crate::case::NfsBlob { path: "A.TXT".into(), data: (0..600u32).map(|i| (i % 251) as u8).collect() }],
            fault: Some(NfsFault::ReadCount { count: 1 }),
            readdir_page: 0,
            use_pmap: false,
        },
    );
    // The READDIR eof mutation witness (A2-1188): two entries read one
    // per page; a client that ignores `eof` stops after the first entry.
    stored.insert(
        2,
        NfsFlowCase {
            cmd: NfsCmd::Ls,
            path: String::new(),
            local: Vec::new(),
            files: vec![
                crate::case::NfsBlob { path: "A.TXT".into(), data: Vec::new() },
                crate::case::NfsBlob { path: "B.BIN".into(), data: Vec::new() },
            ],
            fault: None,
            readdir_page: 1,
            use_pmap: false,
        },
    );
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    let (mut xid_kill, mut bounds_kill, mut noeof_kill) = (false, false, false);
    for c in &stored {
        kill.attempts += 1;
        if !xid_kill {
            if let Ok(r) = crate::nfscp::run_nfscp_flow(c, crate::nfscp::NfsMut::Xid) {
                if !r.passed {
                    xid_kill = true;
                    if kill.signature.is_none() {
                        kill.signature = r.failure_signature.clone();
                    }
                }
            }
        }
        if !bounds_kill {
            if let Ok(r) = crate::nfscp::run_nfscp_flow(c, crate::nfscp::NfsMut::Bounds) {
                if !r.passed {
                    bounds_kill = true;
                    if kill.signature.is_none() {
                        kill.signature = r.failure_signature.clone();
                    }
                }
            }
        }
        if !noeof_kill {
            if let Ok(r) = crate::nfscp::run_nfscp_flow(c, crate::nfscp::NfsMut::NoEof) {
                if !r.passed {
                    noeof_kill = true;
                    if kill.signature.is_none() {
                        kill.signature = r.failure_signature.clone();
                    }
                }
            }
        }
        if xid_kill && bounds_kill && noeof_kill {
            break;
        }
    }
    kill.killed = xid_kill && bounds_kill && noeof_kill;
    let replay = match stored.first() {
        Some(c) => match (
            crate::nfscp::run_nfscp_flow(c, crate::nfscp::NfsMut::Clean),
            crate::nfscp::run_nfscp_flow(c, crate::nfscp::NfsMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("nfscp", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn chime_ay_op_tag(op: ChimeAyOp) -> &'static str {
    match op {
        ChimeAyOp::Probe => "probe",
        ChimeAyOp::Play => "play",
        ChimeAyOp::WriteSeq => "write",
        ChimeAyOp::Boot => "boot",
        ChimeAyOp::Nochime => "nochime",
    }
}

fn run_chime_ay_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<ChimeAyCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_chime_ay", seed, per_seed), chime_ay_gen(), |case: ChimeAyCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(format!("op_{}", chime_ay_op_tag(case.op)));
            a.coverage.insert(if case.card { "card".into() } else { "floating".into() });
            a.coverage.insert(format!("writes_{}", case.writes.len()));
            if matches!(case.op, ChimeAyOp::Nochime | ChimeAyOp::Boot) {
                a.coverage.insert(
                    if crate::chime_ay::ref_nochime(&case.cmdline) {
                        "nochime"
                    } else {
                        "options"
                    }
                    .into(),
                );
            }
            match crate::chime_ay::run_chime_ay(&case, crate::chime_ay::ChimeMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the MissingLatchIdle mutation: one AY
    // register write is enough for the pre-fix order to latch the data
    // byte as the register address (the A2-1161 real-Slot-4 static).
    stored.insert(
        0,
        ChimeAyCase {
            op: ChimeAyOp::WriteSeq,
            card: true,
            t1_saved: 0,
            init_orb: 0x04,
            init_ora: 0,
            writes: vec![(0x08, 12)],
            cmdline: String::new(),
        },
    );
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::chime_ay::run_chime_ay(c, crate::chime_ay::ChimeMut::MissingLatchIdle) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::chime_ay::run_chime_ay(c, crate::chime_ay::ChimeMut::Clean),
            crate::chime_ay::run_chime_ay(c, crate::chime_ay::ChimeMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("chime_ay", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn httpd_op_tag(bytes: &[u8]) -> &'static str {
    if bytes.starts_with(b"GET") {
        "get"
    } else if bytes.starts_with(b"POST") {
        "post"
    } else if bytes.starts_with(b"HEAD") {
        "head"
    } else {
        "other"
    }
}

fn run_httpd_guestbook_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<HttpdCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_httpd_guestbook", seed, budget), httpd_gen(), |case: HttpdCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for op in &case.ops {
                match op {
                    HttpdOp::Request { bytes } => {
                        a.coverage.insert(httpd_op_tag(bytes).into());
                        a.coverage.insert(format!("req_{}", len_bucket(bytes.len() as u64)));
                    }
                    HttpdOp::Tick { .. } => {
                        a.coverage.insert("tick".into());
                    }
                    HttpdOp::Seed { bytes } => {
                        a.coverage.insert("seed".into());
                        a.coverage.insert(format!("seed_{}", len_bucket(bytes.len() as u64)));
                    }
                }
            }
            match crate::httpd_guestbook::run_httpd(&case, crate::httpd_guestbook::HgbMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: a rendered entry with
    // a raw metacharacter is enough for the escaping switch to matter.
    stored.insert(
        0,
        HttpdCase {
            ticks0: 0,
            snap: [0; HGB_SNAP],
            seed: b"<script>x</script>\n".to_vec(),
            ops: vec![HttpdOp::Request {
                bytes: b"GET /guestbook HTTP/1.0\r\n\r\n".to_vec(),
            }],
        },
    );
    let modes = [
        crate::httpd_guestbook::HgbMut::DropEscape,
        crate::httpd_guestbook::HgbMut::TruncateOverlong,
        crate::httpd_guestbook::HgbMut::NoRate,
        crate::httpd_guestbook::HgbMut::NoTraversal,
        crate::httpd_guestbook::HgbMut::AppendNoCap,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::httpd_guestbook::run_httpd(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::httpd_guestbook::run_httpd(c, crate::httpd_guestbook::HgbMut::Clean),
            crate::httpd_guestbook::run_httpd(c, crate::httpd_guestbook::HgbMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("httpd_guestbook", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_ab_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2boot_select", seed, budget), ab_gen(), |case: AbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut one_bank = 0u64;
            let mut wozix = 0u64;
            let mut manual = 0u64;
            let mut large = 0u64;
            for i in &case.inputs {
                if i.banks == 1 {
                    one_bank += 1;
                }
                if i.wozix != 0 {
                    wozix += 1;
                }
                if i.which != 0 {
                    manual += 1;
                }
                if i.banks >= 4 {
                    large += 1;
                }
            }
            if one_bank > 0 {
                a.coverage.insert("one_bank".into());
            }
            if wozix > 0 {
                a.coverage.insert("wozix128_present".into());
            }
            if manual > 0 {
                a.coverage.insert("manual".into());
            }
            if large > 0 {
                a.coverage.insert("large".into());
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2boot_select::run_ab(&case, crate::a2boot_select::AbMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: one aux bank with the
    // slim image present must auto-select /boot/wozix128.
    stored.insert(
        0,
        AbCase {
            inputs: vec![AbInput { banks: 1, which: 0, wozix: 1 }],
        },
    );
    let modes = [
        crate::a2boot_select::AbMut::NoOneBankAuto,
        crate::a2boot_select::AbMut::ParkUnderflow,
        crate::a2boot_select::AbMut::StageLoWrong,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2boot_select::run_ab(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2boot_select::run_ab(c, crate::a2boot_select::AbMut::Clean),
            crate::a2boot_select::run_ab(c, crate::a2boot_select::AbMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2boot_select", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_sia_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<SiaCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_svc_inetd_auto", seed, budget), sia_gen(), |case: SiaCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut auto = 0u64;
            let mut chip = 0u64;
            let mut floor = 0u64;
            let mut optout = 0u64;
            let mut reject = 0u64;
            for i in &case.inputs {
                if i.conf == 4 {
                    auto += 1;
                }
                if i.chip != 0 {
                    chip += 1;
                }
                if i.banks >= 8 {
                    floor += 1;
                }
                if matches!(i.cmdline, 5 | 6 | 7) {
                    optout += 1;
                }
                if i.iconf >= 6 {
                    reject += 1;
                }
            }
            if auto > 0 {
                a.coverage.insert("auto_conf".into());
            }
            if chip > 0 {
                a.coverage.insert("chip".into());
            }
            if floor > 0 {
                a.coverage.insert("at_or_above_floor".into());
            }
            if optout > 0 {
                a.coverage.insert("noinetd".into());
            }
            if reject > 0 {
                a.coverage.insert("inetd_conf_reject".into());
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::svc_inetd_auto::run_sia(&case, crate::svc_inetd_auto::SiaMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: a 7-bank chipped machine
    // with ENABLE_INETD=AUTO must NOT auto-start inetd; the lowered bank
    // floor does.
    stored.insert(
        0,
        SiaCase {
            inputs: vec![SiaInput { banks: 7, chip: 1, conf: 4, cmdline: 0, iconf: 0 }],
        },
    );
    let modes = [
        crate::svc_inetd_auto::SiaMut::AutoBankFloor,
        crate::svc_inetd_auto::SiaMut::AutoOptOut,
        crate::svc_inetd_auto::SiaMut::AutoExplicitNo,
        crate::svc_inetd_auto::SiaMut::ArgvNameMarker,
        crate::svc_inetd_auto::SiaMut::ProbeZero,
        crate::svc_inetd_auto::SiaMut::CrNotLine,
        crate::svc_inetd_auto::SiaMut::HighBitMask,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::svc_inetd_auto::run_sia(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::svc_inetd_auto::run_sia(c, crate::svc_inetd_auto::SiaMut::Clean),
            crate::svc_inetd_auto::run_sia(c, crate::svc_inetd_auto::SiaMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("svc_inetd_auto", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_cb_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cb_pool_geom", seed, budget), cb_gen(), |case: CbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut zero_pool = 0u64;
            let mut live_pool = 0u64;
            let mut bare = 0u64;
            let mut explicit = 0u64;
            let mut child = 0u64;
            let mut wrap = 0u64;
            for i in &case.inputs {
                let pool =
                    crate::cb_pool_geom::ref_pool(i.banks as u32);
                if pool == 0 {
                    zero_pool += 1;
                } else {
                    live_pool += 1;
                }
                match i.arg {
                    0 => bare += 1,
                    18 => child += 1,
                    _ => explicit += 1,
                }
                if matches!(i.arg, 12 | 13 | 14) {
                    wrap += 1;
                }
            }
            if zero_pool > 0 {
                a.coverage.insert("zero_pool".into());
            }
            if live_pool > 0 {
                a.coverage.insert("live_pool".into());
            }
            if bare > 0 {
                a.coverage.insert("bare".into());
            }
            if explicit > 0 {
                a.coverage.insert("explicit".into());
            }
            if child > 0 {
                a.coverage.insert("child".into());
            }
            if wrap > 0 {
                a.coverage.insert("atoi_wrap".into());
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cb_pool_geom::run_cb(&case, crate::cb_pool_geom::CbMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: the A2-1254 live
    // pool (62 probed banks -> 14 pool banks) under a bare `cbank`;
    // the pre-fix build assumed 0 and failed on exactly this.
    stored.insert(
        0,
        CbCase {
            inputs: vec![CbInput { banks: 62, arg: 0 }],
        },
    );
    let modes = [
        crate::cb_pool_geom::CbMut::Reserve47,
        crate::cb_pool_geom::CbMut::Reserve50,
        crate::cb_pool_geom::CbMut::BareAssumesZero,
        crate::cb_pool_geom::CbMut::Pages189,
        crate::cb_pool_geom::CbMut::BankBytes64K,
        crate::cb_pool_geom::CbMut::NoU8Trunc,
        crate::cb_pool_geom::CbMut::ExplicitZeroSkipsStat,
        crate::cb_pool_geom::CbMut::ChildNeedsPool,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cb_pool_geom::run_cb(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cb_pool_geom::run_cb(c, crate::cb_pool_geom::CbMut::Clean),
            crate::cb_pool_geom::run_cb(c, crate::cb_pool_geom::CbMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cb_pool_geom", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}
fn run_lvp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<LvpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_lsslot_via_probe", seed, budget), lvp_gen(), |case: LvpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut via = 0u64;
            let mut gate = 0u64;
            let mut accept = 0u64;
            let mut reject = 0u64;
            for i in &case.inputs {
                match i.kind {
                    0 => {
                        via += 1;
                        if i.a == 0 {
                            accept += 1;
                        } else {
                            reject += 1;
                        }
                    }
                    _ => gate += 1,
                }
            }
            if via > 0 {
                a.coverage.insert("via_probe".into());
            }
            if gate > 0 {
                a.coverage.insert("gate_rule".into());
            }
            if accept > 0 {
                a.coverage.insert("echo_accept".into());
            }
            if reject > 0 {
                a.coverage.insert("echo_reject".into());
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::lsslot_via_probe::run_lvp(&case, crate::lsslot_via_probe::LvpMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: the latch capture reads
    // T1C-L, which the access log catches on any VIA-bus case.
    stored.insert(
        0,
        LvpCase {
            inputs: vec![LvpInput { kind: 0, a: 0, b: 0x33, c: 0, d: 0x10 }],
        },
    );
    let modes = [
        crate::lsslot_via_probe::LvpMut::ViaReadsT1C,
        crate::lsslot_via_probe::LvpMut::ViaWritesT1CH,
        crate::lsslot_via_probe::LvpMut::ViaNoRestore,
        crate::lsslot_via_probe::LvpMut::ViaRestoresEcho1,
        crate::lsslot_via_probe::LvpMut::ViaSkipsIer,
        crate::lsslot_via_probe::LvpMut::ViaOneEcho,
        crate::lsslot_via_probe::LvpMut::ViaEcho2IsEcho1,
        crate::lsslot_via_probe::LvpMut::GateIgnoresW5100,
        crate::lsslot_via_probe::LvpMut::GateIgnoresInternal,
        crate::lsslot_via_probe::LvpMut::GateAnySlot,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::lsslot_via_probe::run_lvp(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::lsslot_via_probe::run_lvp(c, crate::lsslot_via_probe::LvpMut::Clean),
            crate::lsslot_via_probe::run_lvp(c, crate::lsslot_via_probe::LvpMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("lsslot_via_probe", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_ptg_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PtgCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_ping_telnet_guard", seed, budget), ptg_gen(), |case: PtgCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut ping_mode = 0u64;
            let mut telnet = 0u64;
            let mut target = 0u64;
            let mut chip_refusal = 0u64;
            let mut env_netd = 0u64;
            for i in &case.inputs {
                match i.kind {
                    0 => {
                        ping_mode += 1;
                        if i.a == 40 && i.b == 0 {
                            chip_refusal += 1;
                        }
                    }
                    1 => {}
                    2 => {
                        telnet += 1;
                        if i.b == 1 {
                            env_netd += 1;
                        }
                    }
                    _ => target += 1,
                }
            }
            if ping_mode > 0 {
                a.coverage.insert("ping_mode".into());
            }
            if telnet > 0 {
                a.coverage.insert("telnet_cli".into());
            }
            if target > 0 {
                a.coverage.insert("ping_target".into());
            }
            if chip_refusal > 0 {
                a.coverage.insert("chip_icmp_refusal".into());
            }
            if env_netd > 0 {
                a.coverage.insert("backend_netd".into());
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::ping_telnet_guard::run_ptg(&case, crate::ping_telnet_guard::PtgMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: a bare IPv4 with a chip
    // present and no netd must be refused; demoting it to the gateway
    // would silently stamp the serial line.
    stored.insert(
        0,
        PtgCase {
            inputs: vec![PtgInput { kind: 0, a: 40, b: 0, c: 0, d: 0 }],
        },
    );
    let modes = [
        crate::ping_telnet_guard::PtgMut::SerialChipIgnored,
        crate::ping_telnet_guard::PtgMut::PickChipIcmpGateway,
        crate::ping_telnet_guard::PtgMut::SerialReqNotGateway,
        crate::ping_telnet_guard::PtgMut::TelRefuseOff,
        crate::ping_telnet_guard::PtgMut::TelEnvIgnored,
        crate::ping_telnet_guard::PtgMut::TelHelpNoReturn,
        crate::ping_telnet_guard::PtgMut::PingBuildNo80,
        crate::ping_telnet_guard::PtgMut::PingIpv4Loose,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::ping_telnet_guard::run_ptg(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::ping_telnet_guard::run_ptg(c, crate::ping_telnet_guard::PtgMut::Clean),
            crate::ping_telnet_guard::run_ptg(c, crate::ping_telnet_guard::PtgMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("ping_telnet_guard", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_edw_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<EdwCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_ed_dirty_write", seed, budget), edw_gen(), |case: EdwCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut full = 0u64;
            let mut partial = 0u64;
            let mut mutate = 0u64;
            let mut fail = 0u64;
            let mut empty = 0u64;
            let mut quit = 0u64;
            for i in &case.inputs {
                match i.kind {
                    0 => full += 1,
                    1 => partial += 1,
                    2 => mutate += 1,
                    3 => fail += 1,
                    4 => empty += 1,
                    _ => quit += 1,
                }
            }
            if full > 0 {
                a.coverage.insert("full_write".into());
            }
            if partial > 0 {
                a.coverage.insert("partial_write".into());
            }
            if mutate > 0 {
                a.coverage.insert("mutate_sets".into());
            }
            if fail > 0 {
                a.coverage.insert("failed_write".into());
            }
            if empty > 0 {
                a.coverage.insert("empty_full".into());
            }
            if quit > 0 {
                a.coverage.insert("quit_variants".into());
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::ed_dirty_write::run_edw(&case, crate::ed_dirty_write::EdwMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: the exact A2-1251
    // repro (no current file, append, `w <newfile>`, `q`) must quit
    // clean; not clearing dirty on a full write reintroduces the warn.
    stored.insert(
        0,
        EdwCase {
            inputs: vec![EdwInput { kind: 0, a: 0, b: 0, c: 0, d: 0 }],
        },
    );
    let modes = crate::ed_dirty_write::EDW_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::ed_dirty_write::run_edw(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::ed_dirty_write::run_edw(c, crate::ed_dirty_write::EdwMut::Clean),
            crate::ed_dirty_write::run_edw(c, crate::ed_dirty_write::EdwMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("ed_dirty_write", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_gir_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<GirCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_getty_ssc_irq", seed, budget), gir_gen(), |case: GirCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut parse = 0u64;
            let mut getty = 0u64;
            let mut stty = 0u64;
            let mut holder = 0u64;
            let mut force = 0u64;
            let mut program = 0u64;
            for i in &case.inputs {
                match i.kind {
                    0 => parse += 1,
                    1 => {
                        getty += 1;
                        if gir_shape_has_force(1, i.a & 0x1F) {
                            force += 1;
                        }
                        if i.a >> 5 == 0 {
                            program += 1;
                        }
                    }
                    2 => {
                        stty += 1;
                        if gir_shape_has_force(2, i.a & 0x1F) {
                            force += 1;
                        }
                        if i.d == 0 {
                            program += 1;
                        }
                    }
                    _ => holder += 1,
                }
            }
            if parse > 0 {
                a.coverage.insert("parse_args".into());
            }
            if getty > 0 {
                a.coverage.insert("getty_main".into());
            }
            if stty > 0 {
                a.coverage.insert("stty_main".into());
            }
            if holder > 0 {
                a.coverage.insert("holder_scan".into());
            }
            if force > 0 {
                a.coverage.insert("force_override".into());
            }
            if program > 0 {
                a.coverage.insert("irq_programming".into());
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::getty_ssc_irq::run_gir(&case, crate::getty_ssc_irq::GirMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: getty programs the line
    // with SSC_CMD_IRQ_ON; the polled $0B constant must fail the irq check.
    stored.insert(
        0,
        GirCase {
            inputs: vec![GirInput { kind: 1, a: 0, b: 0, c: 0x04, d: 0 }],
        },
    );
    let modes = [
        crate::getty_ssc_irq::GirMut::IrqOnPolled,
        crate::getty_ssc_irq::GirMut::SttyKeepsIrd,
        crate::getty_ssc_irq::GirMut::SttyDefaultZero,
        crate::getty_ssc_irq::GirMut::ParseVerbRaw,
        crate::getty_ssc_irq::GirMut::ParseSerialRaw,
        crate::getty_ssc_irq::GirMut::ParseBaud110,
        crate::getty_ssc_irq::GirMut::ParseFrameCase,
        crate::getty_ssc_irq::GirMut::GettyGateNoForce,
        crate::getty_ssc_irq::GirMut::GettyGateIgnoreHolder,
        crate::getty_ssc_irq::GirMut::GettyGateNoSelf,
        crate::getty_ssc_irq::GirMut::GettyBitsGuard,
        crate::getty_ssc_irq::GirMut::GettyBaudDefault,
        crate::getty_ssc_irq::GirMut::GettySlotPresent,
        crate::getty_ssc_irq::GirMut::SttyGateNoForce,
        crate::getty_ssc_irq::GirMut::SttyGateIgnoreHolder,
        crate::getty_ssc_irq::GirMut::SttyWriteSwap,
        crate::getty_ssc_irq::GirMut::SttyConsoleAlways,
        crate::getty_ssc_irq::GirMut::HolderDropPpp,
        crate::getty_ssc_irq::GirMut::HolderSelf,
        crate::getty_ssc_irq::GirMut::HolderUnused,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::getty_ssc_irq::run_gir(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::getty_ssc_irq::run_gir(c, crate::getty_ssc_irq::GirMut::Clean),
            crate::getty_ssc_irq::run_gir(c, crate::getty_ssc_irq::GirMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("getty_ssc_irq", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

/// Does an argv shape name `-F`? (the force-override coverage class)
fn gir_shape_has_force(kind: u8, shape: u8) -> bool {
    let pool: &[&[&str]] = if kind == 1 {
        crate::getty_ssc_irq::getty_pool()
    } else {
        crate::getty_ssc_irq::stty_pool()
    };
    pool.get(shape as usize).map(|a| a.contains(&"-F")).unwrap_or(false)
}

fn run_tdo_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<TdoCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_tmpfs_dispatch_ops", seed, budget), tdo_gen(), |case: TdoCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            if case.inputs.iter().any(|i| i.kind == 0) { a.coverage.insert("basic_rw".into()); }
            if case.inputs.iter().any(|i| i.kind == 1) { a.coverage.insert("truncate_free".into()); }
            if case.inputs.iter().any(|i| i.kind == 2) { a.coverage.insert("unlink_rename".into()); }
            if case.inputs.iter().any(|i| i.kind == 3) { a.coverage.insert("inode_exhaust".into()); }
            if case.inputs.iter().any(|i| i.kind == 4) { a.coverage.insert("page_exhaust".into()); }
            if case.inputs.iter().any(|i| i.kind == 5) { a.coverage.insert("stat_dir".into()); }
            if case.inputs.iter().any(|i| i.kind == 6) { a.coverage.insert("flat_and_gap".into()); }
            if case.inputs.iter().any(|i| i.kind == 7) { a.coverage.insert("mixed".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::tmpfs_dispatch_ops::run_tdo(&case, crate::tmpfs_dispatch_ops::TdoMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::tmpfs_dispatch_ops::tdo_witness_case());
    let modes = crate::tmpfs_dispatch_ops::TDO_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::tmpfs_dispatch_ops::run_tdo(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::tmpfs_dispatch_ops::run_tdo(c, crate::tmpfs_dispatch_ops::TdoMut::Clean),
            crate::tmpfs_dispatch_ops::run_tdo(c, crate::tmpfs_dispatch_ops::TdoMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("tmpfs_dispatch_ops", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_tio_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<TioCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_telnet_iac_codec", seed, budget), tio_gen(), |case: TioCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            if case.inputs.iter().any(|i| i.kind == 0) { a.coverage.insert("cr_handling".into()); }
            if case.inputs.iter().any(|i| i.kind == 1) { a.coverage.insert("client_negotiation".into()); }
            if case.inputs.iter().any(|i| i.kind == 2) { a.coverage.insert("server_negotiation".into()); }
            if case.inputs.iter().any(|i| i.kind == 3) { a.coverage.insert("subnegotiation".into()); }
            if case.inputs.iter().any(|i| i.kind == 4) { a.coverage.insert("random_stream".into()); }
            if case.inputs.iter().any(|i| i.kind == 5) { a.coverage.insert("escape_outbound".into()); }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 0) { a.coverage.insert("client_cr".into()); }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 1) { a.coverage.insert("server_cr".into()); }
            a.coverage.insert("chunk_invariance".into());
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::telnet_iac_codec::run_tio(&case, crate::telnet_iac_codec::TioMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::telnet_iac_codec::tio_witness_case());
    let modes = crate::telnet_iac_codec::TIO_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::telnet_iac_codec::run_tio(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::telnet_iac_codec::run_tio(c, crate::telnet_iac_codec::TioMut::Clean),
            crate::telnet_iac_codec::run_tio(c, crate::telnet_iac_codec::TioMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("telnet_iac_codec", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_icp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<IcpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_inetd_conf_parse", seed, budget), icp_gen(), |case: IcpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let t = &case.text;
            if t.is_empty() {
                a.coverage.insert("empty_config".into());
            }
            if t.iter().any(|&b| b >= 0x80) {
                a.coverage.insert("highbit".into());
            }
            if t.contains(&b'#') {
                a.coverage.insert("comment".into());
            }
            let lf = t.contains(&b'\n');
            let cr = t.contains(&b'\r');
            if lf && cr {
                a.coverage.insert("crlf".into());
            } else if cr {
                a.coverage.insert("cr_only".into());
            } else if lf {
                a.coverage.insert("lf".into());
            }
            if t.len() >= 198 {
                a.coverage.insert("long_line".into());
            }
            let r = crate::inetd_conf_parse::icp_reference(t);
            if r.rc == 0 {
                if r.svc.is_empty() {
                    a.coverage.insert("empty_config".into());
                } else {
                    a.coverage.insert(format!("services_{}", len_bucket(r.svc.len() as u64)));
                }
                if r.svc.iter().any(|s| s.nargs > 1) {
                    a.coverage.insert("args".into());
                }
            } else if let Some(e) = r.err.as_deref() {
                a.coverage.insert(format!("reject_{}", e.split(' ').next().unwrap_or("?")));
            }
            a.coverage.insert(format!("len_{}", len_bucket(t.len() as u64)));
            match crate::inetd_conf_parse::run_icp(&case, crate::inetd_conf_parse::IcpMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: port 0 must be a
    // `bad port` reject, and the mutation accepts it.
    stored.insert(0, IcpCase::new(b"0 tcp /bin/x\n"));
    let modes = [
        crate::inetd_conf_parse::IcpMut::PortZero,
        crate::inetd_conf_parse::IcpMut::MaskDrop,
        crate::inetd_conf_parse::IcpMut::CRNotTerm,
        crate::inetd_conf_parse::IcpMut::LineCapTight,
        crate::inetd_conf_parse::IcpMut::HashDollar,
        crate::inetd_conf_parse::IcpMut::ProtoUpper,
        crate::inetd_conf_parse::IcpMut::AbsLoose,
        crate::inetd_conf_parse::IcpMut::PortTop,
        crate::inetd_conf_parse::IcpMut::DupMiss,
        crate::inetd_conf_parse::IcpMut::SvcCapEarly,
        crate::inetd_conf_parse::IcpMut::ArgCapEarly,
        crate::inetd_conf_parse::IcpMut::ProgCapEarly,
        crate::inetd_conf_parse::IcpMut::NargsOff,
        crate::inetd_conf_parse::IcpMut::ArgvShift,
        crate::inetd_conf_parse::IcpMut::ProtoStore,
        crate::inetd_conf_parse::IcpMut::BlankReject,
        crate::inetd_conf_parse::IcpMut::TokArray8,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::inetd_conf_parse::run_icp(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::inetd_conf_parse::run_icp(c, crate::inetd_conf_parse::IcpMut::Clean),
            crate::inetd_conf_parse::run_icp(c, crate::inetd_conf_parse::IcpMut::Clean),
        ) {
            (Ok(x), Ok(y)) => x.raw == y.raw,
            _ => false,
        },
        None => false,
    };
    finish(
        "inetd_conf_parse",
        seeds,
        per_seed,
        Instant::now(),
        acc.into_inner().unwrap(),
        Some(kill),
        replay,
        None,
    )
}


fn run_gia_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<GiaCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_getty_service_irq", seed, budget), gia_gen(), |case: GiaCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut boot = 0u64;
            let mut holder = 0u64;
            let mut irq = 0u64;
            let mut yes = 0u64;
            let mut no = 0u64;
            for i in &case.inputs {
                match i.kind {
                    0 => {
                        boot += 1;
                        if i.a == 4 && i.d == 0 {
                            yes += 1;
                        }
                        if i.a == 5 {
                            no += 1;
                        }
                    }
                    1 => holder += 1,
                    _ => irq += 1,
                }
            }
            if boot > 0 {
                a.coverage.insert("boot_gate".into());
            }
            if holder > 0 {
                a.coverage.insert("holder_scan".into());
            }
            if irq > 0 {
                a.coverage.insert("irq_programming".into());
            }
            if yes > 0 {
                a.coverage.insert("getty_yes".into());
            }
            if no > 0 {
                a.coverage.insert("getty_no".into());
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::getty_service_irq::run_gia(&case, crate::getty_service_irq::GiaMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: an AUTO 7-bank machine
    // with an SSC must NOT start getty; the lowered bank floor starts it.
    stored.insert(
        0,
        GiaCase {
            inputs: vec![GiaInput { kind: 0, a: 0, b: 7, c: 1, d: 0 }],
        },
    );
    let modes = [
        crate::getty_service_irq::GiaMut::GettyMinBanks,
        crate::getty_service_irq::GiaMut::GettyIgnoreNetd,
        crate::getty_service_irq::GiaMut::GettyAutoNoBanks,
        crate::getty_service_irq::GiaMut::GettyNoSsc,
        crate::getty_service_irq::GiaMut::GettyRunlevel,
        crate::getty_service_irq::GiaMut::GettyArgsLump,
        crate::getty_service_irq::GiaMut::PgTabStop,
        crate::getty_service_irq::GiaMut::PgFirstSlash,
        crate::getty_service_irq::GiaMut::HolderDropPpp,
        crate::getty_service_irq::GiaMut::HolderUnused,
        crate::getty_service_irq::GiaMut::HolderSubstring,
        crate::getty_service_irq::GiaMut::IrqOnPolled,
        crate::getty_service_irq::GiaMut::SttyKeepsIrd,
        crate::getty_service_irq::GiaMut::SttyDefaultZero,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::getty_service_irq::run_gia(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::getty_service_irq::run_gia(c, crate::getty_service_irq::GiaMut::Clean),
            crate::getty_service_irq::run_gia(c, crate::getty_service_irq::GiaMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("getty_service_irq", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_dc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<DcCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_dirty_cycle", seed, budget), dc_gen(), |case: DcCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut mounts = 0u64;
            let mut syncs = 0u64;
            let mut drops = 0u64;
            let mut checks = 0u64;
            let mut pokes = 0u64;
            for op in &case.ops {
                match op {
                    DcOp::Mount => mounts += 1,
                    DcOp::Sync => syncs += 1,
                    DcOp::Drop => drops += 1,
                    DcOp::Fsck | DcOp::Repair => checks += 1,
                    DcOp::Poke { .. } => pokes += 1,
                    _ => {}
                }
            }
            a.coverage.insert(format!("mounts_{}", len_bucket(mounts)));
            a.coverage.insert(format!("syncs_{}", len_bucket(syncs)));
            a.coverage.insert(format!("drops_{}", len_bucket(drops)));
            a.coverage.insert(format!("checks_{}", len_bucket(checks)));
            if pokes > 0 {
                a.coverage.insert("poked".into());
            }
            match crate::dirty_cycle::run_dc(&case, crate::dirty_cycle::DcMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: a crash after a write
    // must leave the dirty mark on the volume.
    stored.insert(
        0,
        DcCase {
            ops: vec![
                DcOp::Mount,
                DcOp::MkFile { name: 1, data: vec![1] },
                DcOp::Drop,
                DcOp::Fsck,
            ],
        },
    );
    let modes = [
        crate::dirty_cycle::DcMut::NoMarkDirty,
        crate::dirty_cycle::DcMut::StateNotFault,
        crate::dirty_cycle::DcMut::NoTouch,
        crate::dirty_cycle::DcMut::UnfixDropped,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::dirty_cycle::run_dc(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::dirty_cycle::run_dc(c, crate::dirty_cycle::DcMut::Clean),
            crate::dirty_cycle::run_dc(c, crate::dirty_cycle::DcMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("dirty_cycle", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_fd_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<FdCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_fd_bitmap", seed, budget), fd_gen(), |case: FdCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut finds = 0u64;
            let mut sets = 0u64;
            let mut dups = 0u64;
            for op in &case.ops {
                match op {
                    FdOp::Find { .. } => finds += 1,
                    FdOp::Set { .. } => sets += 1,
                    FdOp::Dup { .. } => dups += 1,
                }
            }
            a.coverage.insert(format!("finds_{}", len_bucket(finds)));
            a.coverage.insert(format!("sets_{}", len_bucket(sets)));
            a.coverage.insert(format!("dups_{}", len_bucket(dups)));
            if case.init_map.iter().any(|b| *b != 0) {
                a.coverage.insert("planted_map".into());
            }
            if !case.init_cells.is_empty() {
                a.coverage.insert("planted_cells".into());
            }
            match crate::fd_bitmap::run_fd(&case, crate::fd_bitmap::FdMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: a new fd whose bitmap
    // bit is never set makes the next allocation pick a busy slot.
    stored.insert(
        0,
        FdCase {
            init_map: vec![0; crate::case::FD_PIDS],
            init_cells: vec![],
            ops: vec![
                FdOp::Set { fd: 5, pid: 1, val: 9 },
                FdOp::Find { pid: 1 },
            ],
        },
    );
    let modes = [
        crate::fd_bitmap::FdMut::NoSetBit,
        crate::fd_bitmap::FdMut::NoCellWrite,
        crate::fd_bitmap::FdMut::FindStart4,
        crate::fd_bitmap::FdMut::SetZeroRet,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::fd_bitmap::run_fd(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::fd_bitmap::run_fd(c, crate::fd_bitmap::FdMut::Clean),
            crate::fd_bitmap::run_fd(c, crate::fd_bitmap::FdMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("fd_bitmap", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_dmf_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<DmfCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_dirty_mount_fsck", seed, budget), dmf_gen(), |case: DmfCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut runs = 0u64;
            for op in &case.ops {
                match op {
                    DmfOp::Conf { .. } => {
                        a.coverage.insert("conf".into());
                    }
                    DmfOp::SetState(_) => {
                        a.coverage.insert("state".into());
                    }
                    DmfOp::SetMagic(_) => {
                        a.coverage.insert("magic".into());
                    }
                    DmfOp::Truncate(_) => {
                        a.coverage.insert("truncate".into());
                    }
                    DmfOp::Poke { .. } => {
                        a.coverage.insert("poke".into());
                    }
                    DmfOp::Reset => {
                        a.coverage.insert("reset".into());
                    }
                    DmfOp::Run => {
                        a.coverage.insert("run".into());
                        runs += 1;
                    }
                }
            }
            a.coverage.insert(format!("runs_{}", len_bucket(runs)));
            match crate::dmf::run_dmf(&case, crate::dmf::DmfMode::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: a dirty s_state under a
    // read-only policy is treated as clean by the StateClean mutation.
    stored.insert(
        0,
        DmfCase {
            ops: vec![
                DmfOp::Conf {
                    text: "FSCK_ON_DIRTY=YES\nFSCK_AUTO_REPAIR=NO\nFSCK_IMAGE=/mnt/MINIX".into(),
                },
                DmfOp::SetState(0),
                DmfOp::Run,
            ],
        },
    );
    let modes = [
        crate::dmf::DmfMode::StateClean,
        crate::dmf::DmfMode::AlwaysPreen,
        crate::dmf::DmfMode::UnfixDropped,
        crate::dmf::DmfMode::NoBool,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::dmf::run_dmf(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::dmf::run_dmf(c, crate::dmf::DmfMode::Clean),
            crate::dmf::run_dmf(c, crate::dmf::DmfMode::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("dirty_mount_fsck", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wcc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WccCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_waitcore_childcount", seed, budget), wcc_gen(), |case: WccCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(len_bucket(case.ops.len() as u64));
            for op in &case.ops {
                let tag = match op {
                    crate::case::WccOp::Spawn { .. } => "spawn",
                    crate::case::WccOp::Exit { .. } => "exit",
                    crate::case::WccOp::Reap { .. } => "reap",
                    crate::case::WccOp::Adopt => "adopt",
                    crate::case::WccOp::Plant { .. } => "plant",
                    crate::case::WccOp::Wait { .. } => "wait",
                };
                a.coverage.insert(tag.into());
            }
            match crate::waitcore::run_wcc(&case, crate::waitcore::WccMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // The primary mutation (a non-saturating increment) needs a planted
    // cell at the bound plus a parent write.
    if !stored.is_empty() {
        stored[0] = WccCase {
            ops: vec![
                crate::case::WccOp::Plant { pid: 1, count: 48 },
                crate::case::WccOp::Spawn { child: 2, parent: 1 },
            ],
        };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::waitcore::run_wcc(c, crate::waitcore::WccMut::NoSaturate) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::waitcore::run_wcc(c, crate::waitcore::WccMut::Clean),
            crate::waitcore::run_wcc(c, crate::waitcore::WccMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("waitcore_childcount", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_a2minix_diff_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    // Per-file staging spawns several tool processes per case, so the
    // slice keeps comp's small cap even at the discovery tier (Ci: 1).
    let budget = profile().cases(per_seed).min(4);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AmnCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2minix_diff", seed, budget), a2minix_populate_gen(), |case: AmnCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(len_bucket(case.nodes.len() as u64));
            a.coverage.insert(if case.nodes.iter().any(|n| n.kind == AmnKind::Symlink) { "symlink".into() } else { "no_symlink".into() });
            a.coverage.insert(if case.dest.is_empty() { "root".into() } else { "dest".into() });
            a.coverage.insert(if case.uid != 0 { "uid".into() } else { "uid0".into() });
            match crate::a2minix_populate::run_amn_diff(&case, crate::a2minix_populate::AmnMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // The primary mutation (dropped file) needs a file named `a*`; pin one.
    if !stored.is_empty() {
        stored[0] = AmnCase {
            nodes: vec![
                AmnNode { path: "a".into(), kind: AmnKind::File, data: vec![1, 2, 3, 4], mode: 0o644, link: String::new() },
                AmnNode { path: "b".into(), kind: AmnKind::File, data: vec![5, 6], mode: 0o644, link: String::new() },
            ],
            dest: String::new(),
            mode_override: None,
            exec_aux: None,
            aux: None,
            uid: 0,
            mtime: 0,
        };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::a2minix_populate::run_amn_diff(c, crate::a2minix_populate::AmnMut::FileDropped) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2minix_populate::run_amn_diff(c, crate::a2minix_populate::AmnMut::Clean),
            crate::a2minix_populate::run_amn_diff(c, crate::a2minix_populate::AmnMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2minix_diff", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_bcz_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<BczCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_bc_zpage", seed, budget), bcz_gen(), |case: BczCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            a.coverage.insert(len_bucket(case.len as u64));
            a.coverage.insert(if case.len % 256 == 0 { "page_aligned".into() } else { "page_crossing".into() });
            match crate::bc_zpage::run_bcz(&case, crate::bc_zpage::BczMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // The primary mutation (the x=31 lane skipped) bites any page; pin one.
    if !stored.is_empty() {
        stored[0] = BczCase { len: 0xA5, seed: 0x5A, y: 0x60 };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::bc_zpage::run_bcz(c, crate::bc_zpage::BczMut::StrideTail) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::bc_zpage::run_bcz(c, crate::bc_zpage::BczMut::Clean),
            crate::bc_zpage::run_bcz(c, crate::bc_zpage::BczMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("bc_zpage", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_a2minix_populate_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AmnCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(
            &config("campaign_a2minix_populate", seed, per_seed),
            a2minix_populate_gen(),
            |case: AmnCase| {
                let mut a = acc.lock().unwrap();
                a.run += 1;
                if !case.in_support() {
                    a.discarded += 1;
                    return;
                }
                a.coverage.insert(len_bucket(case.nodes.len() as u64));
                a.coverage.insert(if case.nodes.iter().any(|n| n.kind == AmnKind::File) {
                    "file".into()
                } else {
                    "no_file".into()
                });
                a.coverage.insert(if case.nodes.iter().any(|n| n.kind == AmnKind::Dir) {
                    "dir".into()
                } else {
                    "no_dir".into()
                });
                a.coverage.insert(if case.nodes.iter().any(|n| n.kind == AmnKind::Symlink) {
                    "symlink".into()
                } else {
                    "no_symlink".into()
                });
                a.coverage.insert(if case.nodes.iter().any(|n| n.path.contains('/')) {
                    "nested".into()
                } else {
                    "flat".into()
                });
                // The walk-order != path-order shape (A2-1191's sort).
                let order_shape = case.nodes.iter().any(|d| {
                    d.kind == AmnKind::Dir
                        && case
                            .nodes
                            .iter()
                            .any(|s| s.path.starts_with(&format!("{}!", d.path)))
                        && case.nodes.iter().any(|c| c.path.starts_with(&format!("{}/", d.path)))
                });
                a.coverage.insert(if order_shape { "order_shape".into() } else { "plain".into() });
                a.coverage.insert(if case.dest.is_empty() { "root".into() } else { "dest".into() });
                a.coverage.insert(if case.mode_override.is_some() { "mode".into() } else { "host_mode".into() });
                a.coverage.insert(if case.uid != 0 || case.mtime != 0 { "meta".into() } else { "meta0".into() });
                match crate::a2minix_populate::run_amn(&case, crate::a2minix_populate::AmnMut::Clean) {
                    Ok(r) => {
                        if r.passed {
                            a.passed += 1
                        } else {
                            a.failed += 1
                        }
                    }
                    Err(_) => a.failed += 1,
                }
                let mut s = stored.lock().unwrap();
                if s.len() < STORE {
                    s.push(case);
                }
            },
        );
    }
    let mut stored = stored.into_inner().unwrap();
    // The primary mutation (path sort dropped) needs the ordering shape:
    // `d` sorts before `d!` before `d/x`, but a depth-first walk visits
    // `d/x` before `d!`.
    if !stored.is_empty() {
        stored[0] = AmnCase {
            nodes: vec![
                AmnNode { path: "d".into(), kind: AmnKind::Dir, data: Vec::new(), mode: 0o755, link: String::new() },
                AmnNode { path: "d/x".into(), kind: AmnKind::File, data: vec![1], mode: 0o644, link: String::new() },
                AmnNode { path: "d!".into(), kind: AmnKind::File, data: vec![2], mode: 0o644, link: String::new() },
            ],
            dest: String::new(),
            mode_override: None,
            exec_aux: None,
            aux: None,
            uid: 0,
            mtime: 0,
        };
    }
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    for c in &stored {
        kill.attempts += 1;
        if let Ok(r) = crate::a2minix_populate::run_amn(c, crate::a2minix_populate::AmnMut::SortDropped) {
            if !r.passed {
                kill.killed = true;
                kill.signature = r.failure_signature.clone();
                break;
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2minix_populate::run_amn(c, crate::a2minix_populate::AmnMut::Clean),
            crate::a2minix_populate::run_amn(c, crate::a2minix_populate::AmnMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2minix_populate", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

/// Run the bounded campaign and return the manifest. Timing per slice
/// is measured around the slice body by re-timing in `run_campaign`
/// wrapper: the per-slice `wall_seconds` covers only the counting
/// loop's own elapsed time as recorded by each runner's start point.
pub fn run_campaign(seeds: &[u64], cases_per_seed: u64) -> CampaignManifest {
    run_campaign_profile(seeds, cases_per_seed, None, CampaignProfile::Full)
}

/// A2-1206: the ticket-test entry point — every slice and the real
/// shrink path, with the fixed per-campaign costs cut (see
/// [`CampaignProfile::Ci`]). The CLI entry points above are unchanged.
pub fn run_campaign_ci(seeds: &[u64], cases_per_seed: u64) -> CampaignManifest {
    run_campaign_profile(seeds, cases_per_seed, None, CampaignProfile::Ci)
}

fn run_campaign_profile(
    seeds: &[u64],
    cases_per_seed: u64,
    force_failure: Option<&str>,
    profile: CampaignProfile,
) -> CampaignManifest {
    let prev = CAMPAIGN_PROFILE.with(|c| c.replace(profile));
    let out = run_campaign_with_force_inner(seeds, cases_per_seed, force_failure);
    CAMPAIGN_PROFILE.with(|c| c.set(prev));
    out
}

/// `run_campaign` plus the deliberate negative-control mode: when
/// `force_failure` names a slice, that slice is re-run under its mutation
/// control, marked failed (one synthetic case) and given the captured
/// shrunk counterexample so the CI ticket contract can be exercised on
/// demand. Real failures always get their counterexample captured too.
pub fn run_campaign_with_force(
    seeds: &[u64],
    cases_per_seed: u64,
    force_failure: Option<&str>,
) -> CampaignManifest {
    run_campaign_profile(seeds, cases_per_seed, force_failure, CampaignProfile::Full)
}

/// A2-1206: `run_campaign_with_force` under the CI budget profile, for
/// the ticket tests (all slices, real shrink, cut fixed costs).
pub fn run_campaign_ci_with_force(
    seeds: &[u64],
    cases_per_seed: u64,
    force_failure: Option<&str>,
) -> CampaignManifest {
    run_campaign_profile(seeds, cases_per_seed, force_failure, CampaignProfile::Ci)
}

fn run_campaign_with_force_inner(
    seeds: &[u64],
    cases_per_seed: u64,
    force_failure: Option<&str>,
) -> CampaignManifest {
    let total_start = Instant::now();
    let mut slices = Vec::new();
    for (name, f) in SLICES.iter() {
        let t = Instant::now();
        let mut r = f(seeds, cases_per_seed);
        let _ = name;
        r.wall_seconds = t.elapsed().as_secs_f64();
        r.cases_per_second = if r.wall_seconds > 0.0 {
            r.cases_run as f64 / r.wall_seconds
        } else {
            0.0
        };
        eprintln!(
            "campaign slice {}: run={} passed={} failed={} discarded={} {:.2}s",
            r.slice, r.cases_run, r.passed, r.failed, r.discarded, r.wall_seconds
        );
        slices.push(r);
    }
    // Real failures: capture the shrunk counterexample + replay status.
    for r in slices.iter_mut() {
        if r.failed > 0 && r.failure.is_none() {
            let name = r.slice.clone();
            r.failure = find_failure(&name, seeds, cases_per_seed, false);
        }
    }
    if let Some(name) = force_failure {
        if let Some(r) = slices.iter_mut().find(|r| r.slice == name) {
            if let Some(rec) = find_failure(name, seeds, cases_per_seed, true) {
                r.failed += 1;
                r.cases_run += 1;
                r.failure = Some(rec);
            }
        }
    }
    // A2-1135: real 65C02 guest coverage (a2emu65 --profile) on the four
    // slices that drive guest fixtures, plus an equal-budget uniform vs
    // edge-biased generator comparison. Both passes re-run the shipped
    // fixtures; the manifest records the exact counts.
    let guest_budget = profile().guest_cases(cases_per_seed);
    let (guest_slices, guest_all, guest_windows) = guest_pass(guest_budget);
    let guest_comparison = guest_comparison("bank1", guest_budget).ok();
    let mut pins = tool_pins();
    pins.insert("dut_tree".into(), DUT_TREE.into());
    pins.insert("dut_pin".into(), DUT_SHA.into());
    pins.insert("base_sha".into(), BASE_SHA.into());
    pins.insert("ephyra_rev".into(), EPHYRA_REV.into());
    CampaignManifest {
        schema: "a2-ephyra-campaign-v1".into(),
        task: "A2-1137".into(),
        evidence_tier: "HOST/model+guest-PC".into(),
        baseline_sha: BASE_SHA.into(),
        ephyra_rev: EPHYRA_REV.into(),
        rustc_version: rustc_version(),
        dut_sha: crate::driver::dut_sha(),
        dut_pin: DUT_SHA.into(),
        dut_build_dir: crate::driver::dut_build_dir().map(|p| p.display().to_string()),
        pins,
        replay_commands: replay_commands(cases_per_seed),
        cases_per_seed,
        seeds: seeds.to_vec(),
        total_wall_seconds: total_start.elapsed().as_secs_f64(),
        artifact_sha256: artifact_hashes(),
        guest_runs: guest_all.runs,
        guest_pcs_distinct: guest_all.pcs.len(),
        guest_classes_distinct: guest_classes(&guest_all, &guest_windows),
        guest_irq_runs: guest_all.irq_runs,
        guest_slices,
        guest_comparison,
        slices,
    }
}

fn run_axf_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AxfCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2xterm_cr_font", seed, budget), axf_gen(), |case: AxfCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut feed = 0u64;
            let mut font = 0u64;
            for i in &case.inputs {
                if i.kind == 0 { feed += 1 } else { font += 1 }
            }
            if feed > 0 { a.coverage.insert("feed_scripts".into()); }
            if font > 0 { a.coverage.insert("font_queries".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2xterm_cr_font::run_axf(&case, crate::a2xterm_cr_font::AxfMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: the pre-A2-1256 CR
    // (column reset only, no row advance) must diverge on a bare CR.
    stored.insert(0, AxfCase { inputs: vec![AxfInput { kind: 0, script: 0, font: 0, reply: 0, flags: 0 }] });
    let modes = [
        crate::a2xterm_cr_font::AxfMut::CrNoRowAdvance,
        crate::a2xterm_cr_font::AxfMut::LfNoColReset,
        crate::a2xterm_cr_font::AxfMut::CrlfDoubleNewline,
        crate::a2xterm_cr_font::AxfMut::PairNotBroken,
        crate::a2xterm_cr_font::AxfMut::NoCrFlag,
        crate::a2xterm_cr_font::AxfMut::ScrollTwice,
        crate::a2xterm_cr_font::AxfMut::BackspaceUnderflow,
        crate::a2xterm_cr_font::AxfMut::FixedFontNotChecked,
        crate::a2xterm_cr_font::AxfMut::WidthRange,
        crate::a2xterm_cr_font::AxfMut::HeightNoWrap,
        crate::a2xterm_cr_font::AxfMut::NameLenOff,
        crate::a2xterm_cr_font::AxfMut::NameEmptyOk,
        crate::a2xterm_cr_font::AxfMut::NameTooLongOk,
        crate::a2xterm_cr_font::AxfMut::WordsRange,
        crate::a2xterm_cr_font::AxfMut::ReplyCodeIgnored,
        crate::a2xterm_cr_font::AxfMut::AscentCheckDropped,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2xterm_cr_font::run_axf(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2xterm_cr_font::run_axf(c, crate::a2xterm_cr_font::AxfMut::Clean),
            crate::a2xterm_cr_font::run_axf(c, crate::a2xterm_cr_font::AxfMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2xterm_cr_font", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

type SliceFn = fn(&[u64], u64) -> SliceReport;
const SLICES: [(&str, SliceFn); 197] = [
    ("copy", run_copy),
    ("bank1", run_bank1),
    ("b1c", run_b1c_slice),
    ("kstat", run_kstat_slice),
    ("diff", run_diff_slice),
    ("proc", run_proc_slice),
    ("vfs", run_vfs_slice),
    ("net", run_net_slice),
    ("ssc", run_ssc_slice),
    ("ramworks", run_ramworks_slice),
    ("runlevel", run_runlevel_slice),
    ("kstat_mask", run_kstat_mask_slice),
    ("doas", run_doas_slice),
    ("zx02", run_zx02_slice),
    ("pkg", run_pkg_slice),
    ("perf", run_perf_slice),
    ("sched", run_sched_slice),
    ("comp", run_comp_slice),
    ("nfscp_xdr", run_nfscp_xdr_slice),
    ("msh_redir", run_msh_redir_slice),
    ("prodoscp_fatcp", run_prodoscp_fatcp_slice),
    ("nfscp", run_nfscp_slice),
    ("chime_ay", run_chime_ay_slice),
    ("a2minix_populate", run_a2minix_populate_slice),
    ("bc_zpage", run_bcz_slice),
    ("a2minix_diff", run_a2minix_diff_slice),
    ("waitcore_childcount", run_wcc_slice),
    ("httpd_guestbook", run_httpd_guestbook_slice),
    ("dirty_mount_fsck", run_dmf_slice),
    ("fd_bitmap", run_fd_slice),
    ("dirty_cycle", run_dc_slice),
    ("a2boot_select", run_ab_slice),
    ("svc_inetd_auto", run_sia_slice),
    ("getty_service_irq", run_gia_slice),
    ("a2xterm_cr_font", run_axf_slice),
    ("lsslot_via_probe", run_lvp_slice),
    ("ping_telnet_guard", run_ptg_slice),
    ("ed_dirty_write", run_edw_slice),
    ("getty_ssc_irq", run_gir_slice),
    ("tmpfs_dispatch_ops", run_tdo_slice),
    ("telnet_iac_codec", run_tio_slice),
    ("inetd_conf_parse", run_icp_slice),
    ("cb_pool_geom", run_cb_slice),
    ("rc_conf_parse", run_rcp_slice),
    ("httpd_core_parse", run_hcp_slice),
    ("telnet_iac_proto", run_tip_slice),
    ("pwdb_pwhash", run_pwp_slice),
    ("spflash_core", run_spf_slice),
    ("inetd_telnet_text", run_itt_slice),
    ("bye_unit_handoff", run_buh_slice),
    ("idle_t1_rearm", run_itr_slice),
    ("a2bench_boot", run_bb_slice),
    ("bye_root_handoff", run_brh_slice),
    ("ssc_hold_tx_dirty", run_sht_slice),
    ("a2benchctl_wire", run_abw_slice),
    ("a2boot_auto_select", run_bas_slice),
    ("ksock_udp_reply", run_kur_slice),
    ("ksock_udp_mailbox", run_kum_slice),
    ("a2boot_c010_uname", run_acu_slice),
    ("msh_line_edit", run_mle_slice),
    ("userdb_core", run_udb_slice),
    ("spflash_direct_root", run_sdr_slice),
    ("a2bench_by_handoff", run_abh_slice),
    ("a2boot_c010_release", run_acr_slice),
    ("bye_unit_chainboot", run_buc_slice),
    ("spflash_kernel_root", run_skr_slice),
    ("cogsbench_math_framing", run_cbm_slice),
    ("cogsctl_framing", run_ccf_slice),
    ("cogs_timesync_rtc", run_ct_slice),
    ("a2hud_progress", run_ahp_slice),
    ("cogs_drv_fifo", run_cdf_slice),
    ("lsslot_hw_ids", run_lhi_slice),
    ("maux_resolve_route", run_mrr_slice),
    ("cogs_async_fetch", run_caf_slice),
    ("cogs_offload_callers", run_co_slice),
    ("pty_a2xterm_poll", run_pt_slice),
    ("cogs_aq_once_lease", run_ca_slice),
    ("cogs_hash_pkg_manifest", run_hp_slice),
    ("ls_shellsort_readdir", run_ls_slice),
    ("cogs_resolve_fallthrough", run_rf_slice),
    ("cogs_phasec_stepb_contract", run_ps_slice),
    ("bench_cmd_audit_contract", run_bc_slice),
    ("vfs_mount_fallback", run_vf_slice),
    ("verbose_boot_rc_conf", run_vb_slice),
    ("a2xterm_mock_x11_spans", run_xm_slice),
    ("ansi_color_remote", run_anc_slice),
    ("top_coproc_panel", run_tpc_slice),
    ("wozix_ssh_bridge", run_wsb_slice),
    ("crtblank_screensaver", run_crt_slice),
    ("lsslot_cleanroom_sigs", run_lsc_slice),
    ("crtblank_color_gate", run_cbg_slice),
    ("a2xterm_sgr_lc_overlay", run_asl_slice),
    ("dead_code_trampolines", run_dct_slice),
    ("rc3_p0_fixes", run_rc3_slice),
    ("crt_auto_blank_contract", run_cab_slice),
    ("cogs_xport_lifetime_contract", run_xt_slice),
    ("oft_tag_ksock_pty_contract", run_ot_slice),
    ("cogs_xport_lifetime_harness_contract", run_hn_slice),
    ("crt_auto_blank_wake_contract", run_cw_slice),
    ("pty_sync_ptmp_contract", run_psp_slice),
    ("ptmp_clobber_guard_contract", run_pcg_slice),
    ("oft_tags_and_poll_gate_contract", run_otp_slice),
    ("inetd_disconnect_relisten_contract", run_idr_slice),
    ("a2prof_folded_and_buildvcs_contract", run_afb_slice),
    ("pty_open_exclusivity_contract", run_poe_slice),
    ("inetd_multisession_and_pty_audit_contract", run_ima_slice),
    ("bulkio_page_bound_and_bench_contract", run_bpb_slice),
    ("msh_fork_lc_reload_and_stage_runner_contract", run_mfr_slice),
    ("pty_open_exclusivity_and_inetd_reaccept_contract", run_per_slice),
    ("mshwrap_poll_16bit_clamp_contract", run_msp_slice),
    ("a2mux_core_state_contract", run_amx_slice),
    ("wpu_rp2350_bsp_contract", run_wsp_slice),
    ("wpu_fpga_bus_trace_contract", run_wfb_slice),
    ("wpu_offload_runtime_contract", run_wrt_slice),
    ("maux_rescue_image_contract", run_mri_slice),
    ("wpuasm_and_wpuctl_file_offload_contract", run_wao_slice),
    ("pdos_neg_cache_contract", run_pnc_slice),
    ("a2mux_phase2_detach_reattach_contract", run_am2_slice),
    ("wpu_runtime_verifier_contract", run_wrv_slice),
    ("wpu_trace_wsp_and_wpuctl_contract", run_wtw_slice),
    ("wpu_pack_and_slots_contract", run_wps_slice),
    ("wpu_multiframe_exec_contract", run_wmx_slice),
    ("a2mux_phase34_lifecycle_and_geom_contract", run_am4_slice),
    ("wpu_exec_read_4k_output_contract", run_wxr_slice),
    ("a2mux_phase5_lc_reload_and_margin_contract", run_am5_slice),
    ("w5100_ipraw_icmp_ping_contract", run_pic_slice),
    ("wpu_rle_4k_staged_exec_contract", run_rle_slice),
    ("maux_resolve_clients_contract", run_mrs_slice),
    ("mshwrap_test_t_sigint_contract", run_mst_slice),
    ("userland_polish_contract", run_urp_slice),
    ("process_nice_contract", run_nic_slice),
    ("timezone_parser_and_consumers_contract", run_tzn_slice),
    ("coproc_offload_hotspot_map_contract", run_hsm_slice),
    ("time_cmd_and_offload_switch_contract", run_tsw_slice),
    ("wpu_mmio_and_svc_offload_contract", run_wsv_slice),
    ("wpu_pqc_uov_verify_contract", run_uv_slice),
    ("wpu_e2e_predictive_offload_contract", run_e2e_slice),
    ("wpu_shake_uov_contract", run_wsu_slice),
    ("a2fpga_reducer_rtl_contract", run_afr_slice),
    ("wpu_bus_snoop_coherence_contract", run_wbc_slice),
    ("bank1_pty_busy_refusal_contract", run_bpr_slice),
    ("fpga_crc_seed_streaming_contract", run_fcs_slice),
    ("wpu_wpupred_multibank_contract", run_wpm_slice),
    ("fpga_multilane_reducer_contract", run_mlr_slice),
    ("wpu_multiwindow_prefetch_contract", run_mwp_slice),
    ("drive4_master_fold_contract", run_d4f_slice),
    ("harness_failfast_and_a2xterm_scorer_contract", run_hfs_slice),
    ("userland_cycle_opt_waves12_contract", run_cwo_slice),
    ("tinyfmt_wave9_headroom_contract", run_tw9_slice),
    ("direct_pty_console_busy_contract", run_dpc_slice),
    ("tinyfmt_wave10_headroom_contract", run_twn_slice),
    ("cycle_opt_service_sysmon_top_contract", run_cst_slice),
    ("cycle_opt_ed_and_lc_bench_contract", run_elb_slice),
    ("pty_pair0_isolation_contract", run_pi0_slice),
    ("headroom_tinyfmt_net_wave11_contract", run_hnw_slice),
    ("guest_fopen_raw_io_contract", run_gfr_slice),
    ("headroom_wave13_tui_sscstat_contract", run_w13_slice),
    ("headroom_wave14_base64_cp_contract", run_w14_slice),
    ("headroom_wave15_jq_cron_w5100_contract", run_w15_slice),
    ("headroom_wave16_cogs_spflash_blkbench_contract", run_w16_slice),
    ("msh_prefix_env_export_contract", run_mpe_slice),
    ("headroom_wave17_oz_recipe_sweep_contract", run_w17_slice),
    ("msh_bigscript_4k_buffer_contract", run_bs4_slice),
    ("msh_unified_headroom_prefix_contract", run_muh_slice),
    ("stream_tools_cmp_strings_comm_cycle_contract", run_stc_slice),
    ("service_heap_guard_and_reclaim_contract", run_shg_slice),
    ("native_sbase_text_tools_cycle_contract", run_nst_slice),
    ("jq_raw_io_no_stdio_contract", run_jqr_slice),
    ("maux_fd3_text_decode_contract", run_fd3_slice),
    ("kernel_headroom_patch0056_deadcode_contract", run_kd6_slice),
    ("awk_stack_guard_and_text_decode_contract", run_awg_slice),
    ("hostname_woz0_and_uname_contract", run_hzc_slice),
    ("tar_fsck_pkill_cycle_opt_contract", run_tfp_slice),
    ("woz0_ps1_profile_contract", run_psc_slice),
    ("wpu_output_ceiling_isolation_contract", run_woc_slice),
    ("wpu_slot_addr_abi_contract", run_wsa_slice),
    ("fpga_rw_polarity_observability_contract", run_frp_slice),
    ("wpu_output_ceiling_boundary_isolation_contract", run_wob_slice),
    ("cogs_ab_scorer_manifest_contract", run_abm_slice),
    ("fpga_observability_polarity_contract", run_fop_slice),
    ("cogs_sha256_frame_cap_contract", run_csf_slice),
    ("ls_multicol_fast_stat_contract", run_lmc_slice),
    ("predictor_masked_replay_contract", run_pmr_slice),
    ("msh_prefix_env_assignment_contract", run_mpa_slice),
    ("lsx_recursive_slice_contract", run_lxr_slice),
    ("wpu_cdc_frame_link_contract", run_cdc_slice),
    ("predictor_prime_eval_split_contract", run_pes_slice),
    ("dirent_boundary_roundtrip", run_dbr_slice),
    ("msh_edfix_staging_safety", run_mes_slice),
    ("find_cmd_path_bound", run_fcp_slice),
    ("msh_cmd_pos_reserved", run_mcp_slice),
    ("direct_drv_stride", run_dds_slice),
    ("timeout_nap_and_vfs_mode", run_tnv_slice),
    ("find_wide_dirent_readdirw", run_fwd_slice),
    ("msh_cmd_pos_word_boundary", run_mcb_slice),
    ("dirty_mem_process_contract", run_dmp_slice),
    ("pd_stat_contract", run_pds_slice),
];

/// Single source of truth for the registered slice count (A2-1398):
/// derived from `SLICES` so tests/manifests never duplicate the literal.
pub const SLICE_COUNT: usize = SLICES.len();

// Keep CardState referenced for coverage consumers of copy cases.
#[allow(dead_code)]
fn _card(card: CardState) -> u64 {
    card.index()
}
#[allow(dead_code)]
fn _kinds(k: VfsKind, o: OpKind) -> (VfsKind, OpKind) {
    (k, o)
}
fn run_spf_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<SpfCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_spflash_core", seed, budget), spf_gen(), |case: SpfCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "crc".into(),
                    1 => "frame".into(),
                    2 => "guard".into(),
                    3 => "match".into(),
                    4 => "start".into(),
                    5 => "chunk".into(),
                    _ => "data".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 5 && i.b == 1) { a.coverage.insert("chunk_duplicate".into()); }
            if case.inputs.iter().any(|i| i.kind == 5 && i.b == 2) { a.coverage.insert("chunk_ahead".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && i.b == 0) { a.coverage.insert("root_unknown".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::spflash_core::run_spf(&case, crate::spflash_core::SpfMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::spflash_core::spf_witness_case());
    let modes = crate::spflash_core::SPF_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::spflash_core::run_spf(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::spflash_core::run_spf(c, crate::spflash_core::SpfMut::Clean),
            crate::spflash_core::run_spf(c, crate::spflash_core::SpfMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("spflash_core", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_itt_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<IttCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_inetd_telnet_text", seed, budget), itt_gen(), |case: IttCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "untext".into(),
                    1 => "escape".into(),
                    2 => "gate".into(),
                    _ => "conf".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 1 && i.c == 2) { a.coverage.insert("direct_escape".into()); }
            if case.inputs.iter().any(|i| i.kind == 3 && i.a == 0) { a.coverage.insert("conf_dash_i".into()); }
            if case.inputs.iter().any(|i| i.kind == 0 && i.b == 1) { a.coverage.insert("split_crlf".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::inetd_telnet_text::run_itt(&case, crate::inetd_telnet_text::IttMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::inetd_telnet_text::itt_witness_case());
    let modes = crate::inetd_telnet_text::ITT_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::inetd_telnet_text::run_itt(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::inetd_telnet_text::run_itt(c, crate::inetd_telnet_text::IttMut::Clean),
            crate::inetd_telnet_text::run_itt(c, crate::inetd_telnet_text::IttMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("inetd_telnet_text", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_buh_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<BuhCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_bye_unit_handoff", seed, budget), buh_gen(), |case: BuhCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "cli".into(),
                    1 => "gate".into(),
                    2 => "handoff".into(),
                    _ => "chain".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 1 && i.a == 0) { a.coverage.insert("finish_default".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && i.a == 0) { a.coverage.insert("handoff_good".into()); }
            if case.inputs.iter().any(|i| i.kind == 3 && i.b == 0) { a.coverage.insert("chain_read_fail".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::bye_unit_handoff::run_buh(&case, crate::bye_unit_handoff::BuhMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::bye_unit_handoff::buh_witness_case());
    let modes = crate::bye_unit_handoff::BUH_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::bye_unit_handoff::run_buh(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::bye_unit_handoff::run_buh(c, crate::bye_unit_handoff::BuhMut::Clean),
            crate::bye_unit_handoff::run_buh(c, crate::bye_unit_handoff::BuhMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("bye_unit_handoff", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_itr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<ItrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_idle_t1_rearm", seed, budget), itr_gen(), |case: ItrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "bus".into(),
                    1 => "idle".into(),
                    _ => "recover".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 0) { a.coverage.insert("race_drop".into()); }
            if case.inputs.iter().any(|i| i.kind == 1 && i.a == 0) { a.coverage.insert("rearm".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && i.a == 1) { a.coverage.insert("dead".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::idle_t1_rearm::run_itr(&case, crate::idle_t1_rearm::ItrMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::idle_t1_rearm::itr_witness_case());
    let modes = crate::idle_t1_rearm::ITR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::idle_t1_rearm::run_itr(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::idle_t1_rearm::run_itr(c, crate::idle_t1_rearm::ItrMut::Clean),
            crate::idle_t1_rearm::run_itr(c, crate::idle_t1_rearm::ItrMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("idle_t1_rearm", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_bb_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<BbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2bench_boot", seed, budget), bb_gen(), |case: BbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "boot".into(),
                    1 => "console".into(),
                    2 => "line".into(),
                    3 => "ssc".into(),
                    _ => "guest".into(),
                });
                if inp.kind == 0 {
                    if inp.a == 0 || inp.a > 8 { a.coverage.insert("range".into()); }
                    if inp.b != 0 { a.coverage.insert("nosmart".into()); }
                    if inp.c == 1 { a.coverage.insert("spfail".into()); }
                    if inp.d != 0 { a.coverage.insert("cache".into()); }
                }
                if inp.kind == 1 && (inp.a == 7 || inp.a == 8 || inp.a == 10) { a.coverage.insert("frame".into()); }
                if inp.kind == 1 && inp.a >= 9 && inp.a != 10 { a.coverage.insert("console".into()); }
                if inp.kind == 4 && inp.b != 0 { a.coverage.insert("guest_refuse".into()); }
                if inp.kind == 4 && inp.b == 0 && inp.c == 0 { a.coverage.insert("guest_boot".into()); }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2bench_boot::run_bb(&case, crate::a2bench_boot::BbMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2bench_boot::bb_witness_case());
    let modes = crate::a2bench_boot::BB_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2bench_boot::run_bb(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2bench_boot::run_bb(c, crate::a2bench_boot::BbMut::Clean),
            crate::a2bench_boot::run_bb(c, crate::a2bench_boot::BbMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2bench_boot", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_brh_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<BrhCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_bye_root_handoff", seed, budget), brh_gen(), |case: BrhCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "propagate".into(),
                    1 => "read".into(),
                    _ => "e2e".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 0) { a.coverage.insert("valid_handoff".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && (i.a == 4 || i.a == 5)) { a.coverage.insert("reject".into()); }
            if case.inputs.iter().any(|i| i.kind == 1 && i.a == 0) { a.coverage.insert("unit1_read".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::bye_root_handoff::run_brh(&case, crate::bye_root_handoff::BrhMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::bye_root_handoff::brh_witness_case());
    let modes = crate::bye_root_handoff::BRH_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::bye_root_handoff::run_brh(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::bye_root_handoff::run_brh(c, crate::bye_root_handoff::BrhMut::Clean),
            crate::bye_root_handoff::run_brh(c, crate::bye_root_handoff::BrhMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("bye_root_handoff", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_sht_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<ShtCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_ssc_hold_tx_dirty", seed, budget), sht_gen(), |case: ShtCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "hold".into(),
                    1 => "txbyte".into(),
                    _ => "gate".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 0) { a.coverage.insert("clean_hold".into()); }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 3) { a.coverage.insert("span_expire".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && i.a == 0) { a.coverage.insert("net_off".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::ssc_hold_tx_dirty::run_sht(&case, crate::ssc_hold_tx_dirty::ShtMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::ssc_hold_tx_dirty::sht_witness_case());
    let modes = crate::ssc_hold_tx_dirty::SHT_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::ssc_hold_tx_dirty::run_sht(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::ssc_hold_tx_dirty::run_sht(c, crate::ssc_hold_tx_dirty::ShtMut::Clean),
            crate::ssc_hold_tx_dirty::run_sht(c, crate::ssc_hold_tx_dirty::ShtMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("ssc_hold_tx_dirty", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_abw_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AbwCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2benchctl_wire", seed, budget), abw_gen(), |case: AbwCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "crc".into(),
                    1 => "build".into(),
                    2 => "parse".into(),
                    3 => "stream".into(),
                    4 | 9 => "boot".into(),
                    5 | 6 => "mode".into(),
                    7 => "serial".into(),
                    _ => "text".into(),
                });
                match inp.kind {
                    0 => {
                        if inp.a == 0 { a.coverage.insert("crc-empty".into()); }
                        if inp.a == 16 { a.coverage.insert("crc-long".into()); }
                    }
                    2 => {
                        a.coverage.insert(match inp.a {
                            1 => "short",
                            2 => "magic",
                            3 | 5 => "length",
                            4 => "crc",
                            _ => "valid",
                        }.into());
                    }
                    3 => {
                        if inp.a == 2 || inp.a == 8 { a.coverage.insert("truncated".into()); }
                        if inp.a == 3 || inp.a == 7 { a.coverage.insert("oversized".into()); }
                    }
                    4 => {
                        if inp.a == 0 || inp.a > 8 { a.coverage.insert("range".into()); }
                        match inp.b {
                            1 => { a.coverage.insert("ack".into()); }
                            2 => { a.coverage.insert("ack-bad".into()); }
                            3 | 4 | 5 | 6 => { a.coverage.insert("error".into()); }
                            7 => { a.coverage.insert("corrupt".into()); }
                            8 => { a.coverage.insert("stale".into()); }
                            9 => { a.coverage.insert("wrongtype".into()); }
                            _ => { a.coverage.insert("lost".into()); }
                        }
                        if inp.c > 0 { a.coverage.insert("retry".into()); }
                    }
                    5 => {
                        a.coverage.insert(match inp.a {
                            0 => "console",
                            1 => "binary",
                            _ => "invalid",
                        }.into());
                    }
                    6 => { if inp.a > 1 { a.coverage.insert("guard".into()); } }
                    7 => { if inp.a == 2 { a.coverage.insert("baud-bad".into()); } }
                    9 => { a.coverage.insert("unit-text".into()); }
                    _ => {}
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2benchctl_wire::run_abw(&case, crate::a2benchctl_wire::AbwMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2benchctl_wire::abw_witness_case());
    let modes = crate::a2benchctl_wire::ABW_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2benchctl_wire::run_abw(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2benchctl_wire::run_abw(c, crate::a2benchctl_wire::AbwMut::Clean),
            crate::a2benchctl_wire::run_abw(c, crate::a2benchctl_wire::AbwMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2benchctl_wire", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_bas_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<BasCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2boot_auto_select", seed, budget), bas_gen(), |case: BasCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "count".into(),
                    1 => "mount".into(),
                    _ => "unit".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 6) { a.coverage.insert("ceiling128".into()); }
            if case.inputs.iter().any(|i| i.kind == 1 && i.a == 0) { a.coverage.insert("magic16".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && i.a == 0) { a.coverage.insert("handoff".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2boot_auto_select::run_bas(&case, crate::a2boot_auto_select::BasMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2boot_auto_select::bas_witness_case());
    let modes = crate::a2boot_auto_select::BAS_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2boot_auto_select::run_bas(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2boot_auto_select::run_bas(c, crate::a2boot_auto_select::BasMut::Clean),
            crate::a2boot_auto_select::run_bas(c, crate::a2boot_auto_select::BasMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2boot_auto_select", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_kur_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<KurCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_ksock_udp_reply", seed, budget), kur_gen(), |case: KurCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "ksock_open".into(),
                    1 => "ksock_listen".into(),
                    2 => "accept".into(),
                    3 => "ksock_status".into(),
                    4 => "udp_send".into(),
                    5 => "checkbuf".into(),
                    6 => "write".into(),
                    7 => "read_udp".into(),
                    8 => "read_tcp".into(),
                    _ => "reply".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 4 && i.c == 2) {
                a.coverage.insert("empty_hostport".into());
            }
            if case.inputs.iter().any(|i| i.kind == 4 && (i.b as usize) == 2) {
                a.coverage.insert("non_ok_status".into());
            }
            if case.inputs.iter().any(|i| i.kind == 6 && i.a == 1 && (i.b as usize) == 6) {
                a.coverage.insert("udp_past_cap".into());
            }
            if case.inputs.iter().any(|i| i.kind == 7 && (i.a as usize) == 0) {
                a.coverage.insert("zero_datagram".into());
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::ksock_udp_reply::run_kur(&case, crate::ksock_udp_reply::KurMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness: every mutation has a tripwire in this bundle.
    stored.insert(0, KurCase { inputs: crate::case::kur_witness_inputs() });
    let modes = crate::ksock_udp_reply::KUR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::ksock_udp_reply::run_kur(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::ksock_udp_reply::run_kur(c, crate::ksock_udp_reply::KurMut::Clean),
            crate::ksock_udp_reply::run_kur(c, crate::ksock_udp_reply::KurMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("ksock_udp_reply", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_kum_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<KumCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_ksock_udp_mailbox", seed, budget), kum_gen(), |case: KumCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "recv".into(),
                    1 => "send".into(),
                    _ => "poll".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 2) { a.coverage.insert("recv255".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && i.a == 1) { a.coverage.insert("empty".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && i.a == 2) { a.coverage.insert("unbound".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::ksock_udp_mailbox::run_kum(&case, crate::ksock_udp_mailbox::KumMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::ksock_udp_mailbox::kum_witness_case());
    let modes = crate::ksock_udp_mailbox::KUM_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::ksock_udp_mailbox::run_kum(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::ksock_udp_mailbox::run_kum(c, crate::ksock_udp_mailbox::KumMut::Clean),
            crate::ksock_udp_mailbox::run_kum(c, crate::ksock_udp_mailbox::KumMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("ksock_udp_mailbox", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_acu_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AcuCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2boot_c010_uname", seed, budget), acu_gen(), |case: AcuCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "kbd".into(),
                    _ => "stamp".into(),
                });
                if inp.kind == 0 && inp.a != 0 && inp.b == 0 { a.coverage.insert("stale-only".into()); }
                if inp.kind == 0 && inp.b != 0 { a.coverage.insert("fresh".into()); }
                if inp.kind == 1 && inp.a == 0 { a.coverage.insert("stamp-valid".into()); }
                if inp.kind == 1 && inp.a == 1 { a.coverage.insert("stamp-absent".into()); }
                if inp.kind == 1 && inp.a >= 2 { a.coverage.insert("stamp-malformed".into()); }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2boot_c010_uname::run_acu(&case, crate::a2boot_c010_uname::AcuMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2boot_c010_uname::acu_witness_case());
    let modes = crate::a2boot_c010_uname::ACU_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2boot_c010_uname::run_acu(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2boot_c010_uname::run_acu(c, crate::a2boot_c010_uname::AcuMut::Clean),
            crate::a2boot_c010_uname::run_acu(c, crate::a2boot_c010_uname::AcuMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2boot_c010_uname", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_mle_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MleCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_msh_line_edit", seed, budget), mle_gen(), |case: MleCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "edit".into(),
                    1 => "ctrl".into(),
                    2 => "history".into(),
                    _ => "tab".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 3 && i.a == 0) { a.coverage.insert("tab_unique".into()); }
            if case.inputs.iter().any(|i| i.kind == 3 && i.a == 6) { a.coverage.insert("tab_over120".into()); }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 2) { a.coverage.insert("insert_max".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::msh_line_edit::run_mle(&case, crate::msh_line_edit::MleMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::msh_line_edit::mle_witness_case());
    let modes = crate::msh_line_edit::MLE_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::msh_line_edit::run_mle(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::msh_line_edit::run_mle(c, crate::msh_line_edit::MleMut::Clean),
            crate::msh_line_edit::run_mle(c, crate::msh_line_edit::MleMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("msh_line_edit", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_udb_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<UdbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_userdb_core", seed, budget), udb_gen(), |case: UdbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "valid_name".into(),
                    1 => "parse".into(),
                    2 => "next_uid".into(),
                    3 => "uid_used".into(),
                    4 => "find".into(),
                    5 => "line".into(),
                    6 => "insert".into(),
                    _ => "remove".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 9) { a.coverage.insert("name_len17".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && i.a == 5) { a.coverage.insert("next_cap".into()); }
            if case.inputs.iter().any(|i| i.kind == 6 && i.a == 1) { a.coverage.insert("insert_lead_nl".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::userdb_core::run_udb(&case, crate::userdb_core::UdbMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::userdb_core::udb_witness_case());
    let modes = crate::userdb_core::UDB_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::userdb_core::run_udb(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::userdb_core::run_udb(c, crate::userdb_core::UdbMut::Clean),
            crate::userdb_core::run_udb(c, crate::userdb_core::UdbMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("userdb_core", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_sdr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<SdrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_spflash_direct_root", seed, budget), sdr_gen(), |case: SdrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for c in crate::spflash_direct_root::sdr_classes(&case) {
                a.coverage.insert(c.into());
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::spflash_direct_root::run_sdr(&case, crate::spflash_direct_root::SdrMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::spflash_direct_root::sdr_witness_case());
    let modes = crate::spflash_direct_root::SDR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::spflash_direct_root::run_sdr(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::spflash_direct_root::run_sdr(c, crate::spflash_direct_root::SdrMut::Clean),
            crate::spflash_direct_root::run_sdr(c, crate::spflash_direct_root::SdrMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("spflash_direct_root", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_abh_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AbhCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2bench_by_handoff", seed, budget), abh_gen(), |case: AbhCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "magic".into(),
                    1 => "addrs".into(),
                    2 => "jmp_order".into(),
                    3 => "gating".into(),
                    4 => "checker".into(),
                    5 => "header".into(),
                    6 => "simulate_ok".into(),
                    _ => "simulate_fail".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 6 && i.b == 1) { a.coverage.insert("unit2".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2bench_by_handoff::run_abh(&case, crate::a2bench_by_handoff::AbhMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2bench_by_handoff::abh_witness_case());
    let modes = crate::a2bench_by_handoff::ABH_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2bench_by_handoff::run_abh(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2bench_by_handoff::run_abh(c, crate::a2bench_by_handoff::AbhMut::Clean),
            crate::a2bench_by_handoff::run_abh(c, crate::a2bench_by_handoff::AbhMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2bench_by_handoff", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_acr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AcrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2boot_c010_release", seed, budget), acr_gen(), |case: AcrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "preclear".into(),
                    1 => "sim_stale".into(),
                    2 => "test_script".into(),
                    3 => "bss_alias".into(),
                    4 => "builder".into(),
                    5 => "patch_reader".into(),
                    _ => "uname_sim".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 6 && i.a == 0) { a.coverage.insert("valid_stamp".into()); }
            if case.inputs.iter().any(|i| i.kind == 6 && i.a == 4) { a.coverage.insert("bad_month".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2boot_c010_release::run_acr(&case, crate::a2boot_c010_release::AcrMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2boot_c010_release::acr_witness_case());
    let modes = crate::a2boot_c010_release::ACR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2boot_c010_release::run_acr(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2boot_c010_release::run_acr(c, crate::a2boot_c010_release::AcrMut::Clean),
            crate::a2boot_c010_release::run_acr(c, crate::a2boot_c010_release::AcrMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2boot_c010_release", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_buc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<BucCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_bye_unit_chainboot", seed, budget), buc_gen(), |case: BucCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "patch".into(),
                    1 => "header".into(),
                    2 => "checker_unit".into(),
                    3 => "checker_args".into(),
                    4 => "cli_sim".into(),
                    _ => "kernel_sim".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 4 && i.a == 2) { a.coverage.insert("unit8".into()); }
            if case.inputs.iter().any(|i| i.kind == 5 && i.a == 9) { a.coverage.insert("unit9_reject".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::bye_unit_chainboot::run_buc(&case, crate::bye_unit_chainboot::BucMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::bye_unit_chainboot::buc_witness_case());
    let modes = crate::bye_unit_chainboot::BUC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::bye_unit_chainboot::run_buc(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::bye_unit_chainboot::run_buc(c, crate::bye_unit_chainboot::BucMut::Clean),
            crate::bye_unit_chainboot::run_buc(c, crate::bye_unit_chainboot::BucMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("bye_unit_chainboot", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_skr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<SkrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_spflash_kernel_root", seed, budget), skr_gen(), |case: SkrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for c in crate::spflash_kernel_root::skr_classes(&case) {
                a.coverage.insert(c.to_string());
            }
            match crate::spflash_kernel_root::run_skr(&case, crate::spflash_kernel_root::SkrMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::spflash_kernel_root::skr_witness_case());
    let modes = crate::spflash_kernel_root::SKR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::spflash_kernel_root::run_skr(c, m) {
                if !r.passed {
                    // Campaign kill = every mutation dies on some stored case;
                    // witness-first ordering kills all 14 on case 0 when clean.
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::spflash_kernel_root::run_skr(c, crate::spflash_kernel_root::SkrMut::Clean),
            crate::spflash_kernel_root::run_skr(c, crate::spflash_kernel_root::SkrMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("spflash_kernel_root", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_cbm_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CbmCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogsbench_math_framing", seed, budget), cbm_gen(), |case: CbmCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "parse".into(),
                    1 => "frame".into(),
                    2 => "tcpping".into(),
                    3 => "stats".into(),
                    4 => "kbps".into(),
                    5 => "ticks".into(),
                    6 => "utoa".into(),
                    7 => "kv".into(),
                    _ => "kvs".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 1 && i.b == 0) { a.coverage.insert("len0".into()); }
            if case.inputs.iter().any(|i| i.kind == 1 && i.b >= 0x8000) { a.coverage.insert("len_hi".into()); }
            if case.inputs.iter().any(|i| i.kind == 4 && i.b == 0) { a.coverage.insert("zero_ticks".into()); }
            if case.inputs.iter().any(|i| i.kind == 4 && i.a > 0x00FF_FFFF) { a.coverage.insert("bytes_clamp".into()); }
            if case.inputs.iter().any(|i| i.kind == 6 && i.b <= 4) { a.coverage.insert("utoa_trunc".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogsbench_math_framing::run_cbm(&case, crate::cogsbench_math_framing::CbmMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogsbench_math_framing::cbm_witness_case());
    let modes = crate::cogsbench_math_framing::CBM_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogsbench_math_framing::run_cbm(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogsbench_math_framing::run_cbm(c, crate::cogsbench_math_framing::CbmMut::Clean),
            crate::cogsbench_math_framing::run_cbm(c, crate::cogsbench_math_framing::CbmMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogsbench_math_framing", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_ccf_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CcfCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogsctl_framing", seed, budget), ccf_gen(), |case: CcfCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "scan".into(),
                    1 => "join".into(),
                    2 => "hash".into(),
                    3 => "netinfo".into(),
                    4 => "cardinfo".into(),
                    5 => "tlsinfo".into(),
                    6 => "time".into(),
                    7 => "format".into(),
                    8 => "secret".into(),
                    9 => "meter".into(),
                    10 => "parse".into(),
                    _ => "frame".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 2 && i.a == 3) { a.coverage.insert("hash_2045".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && i.a == 4) { a.coverage.insert("hash_2046_reject".into()); }
            if case.inputs.iter().any(|i| i.kind == 11 && i.a == 15) { a.coverage.insert("frame_2048".into()); }
            if case.inputs.iter().any(|i| i.kind == 11 && i.a == 5) { a.coverage.insert("frame_rxmax".into()); }
            if case.inputs.iter().any(|i| i.kind == 11 && i.a == 2) { a.coverage.insert("frame_refused".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogsctl_framing::run_ccf(&case, crate::cogsctl_framing::CcfMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogsctl_framing::ccf_witness_case());
    let modes = crate::cogsctl_framing::CCF_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogsctl_framing::run_ccf(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogsctl_framing::run_ccf(c, crate::cogsctl_framing::CcfMut::Clean),
            crate::cogsctl_framing::run_ccf(c, crate::cogsctl_framing::CcfMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogsctl_framing", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_ct_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CtCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_timesync_rtc", seed, budget), ct_gen(), |case: CtCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "le32".into(),
                    1 => "frame".into(),
                    2 => "time".into(),
                    3 => "prefs".into(),
                    4 => "local".into(),
                    _ => "choose".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 1 && i.pos > 0) { a.coverage.insert("frame_off".into()); }
            if case.inputs.iter().any(|i| i.kind == 1 && i.bytes.len() < 3) { a.coverage.insert("frame_short".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && i.bytes.len() == 4) { a.coverage.insert("time_len4".into()); }
            if case.inputs.iter().any(|i| i.kind == 3 && i.bytes.len() >= 5) { a.coverage.insert("prefs_full".into()); }
            if case.inputs.iter().any(|i| i.kind == 4 && i.tz < 0) { a.coverage.insert("local_neg".into()); }
            if case.inputs.iter().any(|i| i.kind == 4 && i.tz > 0) { a.coverage.insert("local_pos".into()); }
            if case.inputs.iter().any(|i| i.kind == 5 && i.tflag == 1 && i.lflag == 1) { a.coverage.insert("choose_both".into()); }
            if case.inputs.iter().any(|i| i.kind == 5 && i.tflag == 0 && i.lflag == 0) { a.coverage.insert("choose_none".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_timesync_rtc::run_ct(&case, crate::cogs_timesync_rtc::CtMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_timesync_rtc::ct_witness_case());
    let modes = crate::cogs_timesync_rtc::CT_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_timesync_rtc::run_ct(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_timesync_rtc::run_ct(c, crate::cogs_timesync_rtc::CtMut::Clean),
            crate::cogs_timesync_rtc::run_ct(c, crate::cogs_timesync_rtc::CtMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogs_timesync_rtc", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_ahp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AhpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2hud_progress", seed, budget), ahp_gen(), |case: AhpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "bench_label".into(),
                    1 => "bench_counters".into(),
                    2 => "spinner".into(),
                    _ => "flash_format".into(),
                });
                if inp.kind == 0 {
                    if inp.a == 0x28 { a.coverage.insert("bench_run".into()); }
                    if inp.a == 0x30 { a.coverage.insert("bench_boot".into()); }
                    if !matches!(inp.a, 0x20 | 0x22 | 0x24 | 0x26 | 0x28 | 0x2A | 0x2C | 0x2E | 0x30) {
                        a.coverage.insert("bench_default".into());
                    }
                    if (inp.b >> 8) & 1 == 0 { a.coverage.insert("bench_refused".into()); }
                    if (inp.b >> 9) & 1 != 0 { a.coverage.insert("bench_serial".into()); }
                }
                if inp.kind == 1 {
                    if inp.a != 0 || inp.b != 0 { a.coverage.insert("bench_dec_wide".into()); }
                    if inp.c == 0xFFFF || inp.d == 0xFFFF { a.coverage.insert("bench_dec_max".into()); }
                }
                if inp.kind == 2 && inp.b >= 32 { a.coverage.insert("spinner_multi".into()); }
                if inp.kind == 3 {
                    if inp.c == 0 { a.coverage.insert("flash_zero".into()); }
                    if inp.c != 0 && inp.b >= inp.c { a.coverage.insert("flash_clamp".into()); }
                    if inp.a >= 10 { a.coverage.insert("flash_alpha".into()); }
                    if inp.b >= 10000 || inp.c >= 10000 { a.coverage.insert("flash_wide".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2hud_progress::run_ahp(&case, crate::a2hud_progress::AhpMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2hud_progress::ahp_witness_case());
    let modes = crate::a2hud_progress::AHP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2hud_progress::run_ahp(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2hud_progress::run_ahp(c, crate::a2hud_progress::AhpMut::Clean),
            crate::a2hud_progress::run_ahp(c, crate::a2hud_progress::AhpMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2hud_progress", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_cdf_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CdfCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_drv_fifo", seed, budget), cdf_gen(), |case: CdfCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "patch".into(),
                    1 => "bounds".into(),
                    2 => "len".into(),
                    3 => "entry".into(),
                    _ => "transact".into(),
                });
                if inp.kind == 4 {
                    let events = inp.p6 & 7;
                    let ghost = (inp.p6 >> 7) & 1;
                    let rxcap = inp.p9 >> 8;
                    let budget = inp.p9 & 0xFF;
                    if ghost == 1 { a.coverage.insert("ghost".into()); }
                    if events == 3 { a.coverage.insert("card_refusal".into()); }
                    if events == 5 { a.coverage.insert("event_bound".into()); }
                    if events == 2 { a.coverage.insert("socket_error".into()); }
                    if events == 4 { a.coverage.insert("big_event".into()); }
                    if inp.p7 == 0 { a.coverage.insert("mute".into()); }
                    if inp.p8 > rxcap { a.coverage.insert("truncate".into()); }
                    if inp.p8 == 0 && inp.p7 != 0 { a.coverage.insert("empty_reply".into()); }
                    if inp.p4 >= 256 { a.coverage.insert("page_send".into()); }
                    if inp.p5 != 255 { a.coverage.insert("tx_room".into()); }
                    if inp.p1 == 1 { a.coverage.insert("dirty_gate".into()); }
                    if budget == 0 { a.coverage.insert("budget_default".into()); }
                }
                if inp.kind == 3 && inp.p4 == 1 { a.coverage.insert("sync_dead".into()); }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_drv_fifo::run_cdf(&case, crate::cogs_drv_fifo::CdfMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_drv_fifo::cdf_witness_case());
    let modes = crate::cogs_drv_fifo::CDF_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_drv_fifo::run_cdf(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_drv_fifo::run_cdf(c, crate::cogs_drv_fifo::CdfMut::Clean),
            crate::cogs_drv_fifo::run_cdf(c, crate::cogs_drv_fifo::CdfMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogs_drv_fifo", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_lhi_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<LhiCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_lsslot_hw_ids", seed, budget), lhi_gen(), |case: LhiCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut cogs = 0u64;
            let mut accept = 0u64;
            let mut reject = 0u64;
            let mut page_crc = 0u64;
            let mut page_tag = 0u64;
            let mut page_softsp = 0u64;
            for i in &case.inputs {
                match i.kind {
                    0 => {
                        cogs += 1;
                        if crate::lsslot_hw_ids::ref_cogs_samples(i.a, i.b, i.c, i.d).cogs_ok == 1 {
                            accept += 1;
                        } else {
                            reject += 1;
                        }
                    }
                    1 => match i.b {
                        4 | 8 => page_crc += 1,
                        5 | 9 => page_softsp += 1,
                        _ => page_tag += 1,
                    },
                    _ => {
                        match crate::lsslot_hw_ids::ref_aux_kind(i.a as u32) {
                            "stock aux" => {
                                a.coverage.insert("aux_stock".into());
                            }
                            "expanded aux" => {
                                a.coverage.insert("aux_expanded".into());
                            }
                            _ => {
                                a.coverage.insert("aux_ramworks".into());
                            }
                        }
                        a.coverage.insert("aux_line".into());
                    }
                }
            }
            if cogs > 0 {
                a.coverage.insert("cogs_probe".into());
            }
            if accept > 0 {
                a.coverage.insert("cogs_accept".into());
            }
            if reject > 0 {
                a.coverage.insert("cogs_reject".into());
            }
            if page_crc > 0 {
                a.coverage.insert("page_crc".into());
            }
            if page_tag > 0 {
                a.coverage.insert("page_tag".into());
            }
            if page_softsp > 0 {
                a.coverage.insert("page_softsp".into());
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::lsslot_hw_ids::run_lhi(&case, crate::lsslot_hw_ids::LhiMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: a card whose first ID
    // sample is $00 -- the ID check is what rejects it.
    stored.insert(
        0,
        LhiCase {
            inputs: vec![LhiInput { kind: 0, a: 8, b: 4, c: 0x50, d: 1 }],
        },
    );
    let modes = [
        crate::lsslot_hw_ids::LhiMut::CogsIgnoresId,
        crate::lsslot_hw_ids::LhiMut::CogsAcceptsFfStatus,
        crate::lsslot_hw_ids::LhiMut::CogsAcceptsZeroVersion,
        crate::lsslot_hw_ids::LhiMut::CogsAcceptsIdVersion,
        crate::lsslot_hw_ids::LhiMut::CogsVersionMoves,
        crate::lsslot_hw_ids::LhiMut::CogsOneSampleOk,
        crate::lsslot_hw_ids::LhiMut::CogsEmptyOk,
        crate::lsslot_hw_ids::LhiMut::A2picoWrongCrc,
        crate::lsslot_hw_ids::LhiMut::A2picoTagCaseFold,
        crate::lsslot_hw_ids::LhiMut::A2picoTagPartial,
        crate::lsslot_hw_ids::LhiMut::A2picoCrcInit,
        crate::lsslot_hw_ids::LhiMut::A2picoOnlyCrc,
        crate::lsslot_hw_ids::LhiMut::SoftspNoOverlapReset,
        crate::lsslot_hw_ids::LhiMut::AuxKib32,
        crate::lsslot_hw_ids::LhiMut::AuxKindBoundary,
        crate::lsslot_hw_ids::LhiMut::AuxKindStock,
        crate::lsslot_hw_ids::LhiMut::ProbeDataRead,
        crate::lsslot_hw_ids::LhiMut::ProbeControlRead,
        crate::lsslot_hw_ids::LhiMut::ProbeIndexed,
        crate::lsslot_hw_ids::LhiMut::ProbeStore,
        crate::lsslot_hw_ids::LhiMut::ProbeGateDropInternal,
        crate::lsslot_hw_ids::LhiMut::A2picoGateIgnoresCogs,
        crate::lsslot_hw_ids::LhiMut::FmtPluralBroken,
        crate::lsslot_hw_ids::LhiMut::FmtUnitBroken,
        crate::lsslot_hw_ids::LhiMut::FmtZeroUnknown,
        crate::lsslot_hw_ids::LhiMut::FmtDropsKib,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::lsslot_hw_ids::run_lhi(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::lsslot_hw_ids::run_lhi(c, crate::lsslot_hw_ids::LhiMut::Clean),
            crate::lsslot_hw_ids::run_lhi(c, crate::lsslot_hw_ids::LhiMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("lsslot_hw_ids", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_mrr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MrrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_maux_resolve_route", seed, budget), mrr_gen(), |case: MrrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "parse".into(),
                    1 => "lookup".into(),
                    2 => "table".into(),
                    3 => "get".into(),
                    4 => "sl0".into(),
                    5 => "dmesg".into(),
                    6 => "hosts".into(),
                    7 => "resolv".into(),
                    8 => "candidate".into(),
                    9 | 10 => "build".into(),
                    _ => "accept".into(),
                });
                if inp.kind == 0 && inp.text.contains(&b'\r') { a.coverage.insert("crlf".into()); }
                if inp.kind == 1 && (inp.a & 3) == 1 { a.coverage.insert("fallback".into()); }
                if inp.kind == 1 && (inp.a & 3) == 3 { a.coverage.insert("both_chips".into()); }
                if inp.kind == 6 && inp.name.iter().any(|c| c.is_ascii_uppercase()) { a.coverage.insert("hosts_case".into()); }
                if inp.kind == 8 { a.coverage.insert("search_list".into()); }
                if inp.kind == 11 && inp.text.len() < 30 { a.coverage.insert("short_packet".into()); }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::maux_resolve_route::run_mrr(&case, crate::maux_resolve_route::MrrMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::maux_resolve_route::mrr_witness_case());
    let modes = crate::maux_resolve_route::MRR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::maux_resolve_route::run_mrr(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::maux_resolve_route::run_mrr(c, crate::maux_resolve_route::MrrMut::Clean),
            crate::maux_resolve_route::run_mrr(c, crate::maux_resolve_route::MrrMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("maux_resolve_route", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_caf_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CafCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_async_fetch", seed, budget), caf_gen(), |case: CafCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "aq".into(),
                    1 => "http_build".into(),
                    2 => "json".into(),
                    3 => "parse".into(),
                    4 => "hash".into(),
                    _ => "url".into(),
                });
                if inp.kind == 0 {
                    match inp.p4 {
                        1 => { a.coverage.insert("data_event".into()); }
                        2 => { a.coverage.insert("http_done".into()); }
                        3 => { a.coverage.insert("error_event".into()); }
                        4 => { a.coverage.insert("skipped_event".into()); }
                        _ => { a.coverage.insert("no_event".into()); }
                    }
                    if inp.p6 & 1 != 0 { a.coverage.insert("double_submit".into()); }
                    if inp.p6 & 2 != 0 { a.coverage.insert("raw_write_busy".into()); }
                    if inp.p6 & 4 != 0 { a.coverage.insert("send_fail".into()); }
                    if inp.p6 & 8 != 0 { a.coverage.insert("second_open".into()); }
                    if inp.p0 != 0 { a.coverage.insert("lease_refused".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_async_fetch::run_caf(&case, crate::cogs_async_fetch::CafMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_async_fetch::caf_witness_case());
    let modes = crate::cogs_async_fetch::CAF_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_async_fetch::run_caf(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_async_fetch::run_caf(c, crate::cogs_async_fetch::CafMut::Clean),
            crate::cogs_async_fetch::run_caf(c, crate::cogs_async_fetch::CafMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogs_async_fetch", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_co_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CoCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_offload_callers", seed, budget), co_gen(), |case: CoCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "resolve".into(),
                    1 => "random".into(),
                    2 => "dispatch".into(),
                    3 => "status".into(),
                    _ => "chunk".into(),
                });
                if inp.kind == 2 && inp.p0 == 1 { a.coverage.insert("https".into()); }
                if inp.kind == 2 && inp.p0 != 1 { a.coverage.insert("plain".into()); }
                if inp.kind == 0 && inp.p2 == 1 { a.coverage.insert("not_joined".into()); }
                if inp.kind == 0 && inp.p2 == 2 { a.coverage.insert("dns_fail".into()); }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_offload_callers::run_co(&case, crate::cogs_offload_callers::CoMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_offload_callers::co_witness_case());
    let modes = crate::cogs_offload_callers::CO_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_offload_callers::run_co(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_offload_callers::run_co(c, crate::cogs_offload_callers::CoMut::Clean),
            crate::cogs_offload_callers::run_co(c, crate::cogs_offload_callers::CoMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogs_offload_callers", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_ca_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CaCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_aq_once_lease", seed, budget), ca_gen(), |case: CaCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "time".into(),
                    1 => "random".into(),
                    2 => "open".into(),
                    3 => "hash".into(),
                    _ => "clock".into(),
                });
            }
            if case.inputs.iter().any(|i| i.kind == 0 && i.p3 < 3) { a.coverage.insert("time_clamp".into()); }
            if case.inputs.iter().any(|i| i.kind == 0 && i.p1 == 5) { a.coverage.insert("time_deadline".into()); }
            if case.inputs.iter().any(|i| i.kind == 1 && i.p2 > 255) { a.coverage.insert("random_chunk".into()); }
            if case.inputs.iter().any(|i| i.kind == 1 && i.p1 == 1) { a.coverage.insert("random_short".into()); }
            if case.inputs.iter().any(|i| i.kind == 2 && i.p0 != 0) { a.coverage.insert("lease_fail".into()); }
            if case.inputs.iter().any(|i| i.kind == 3) { a.coverage.insert("hash".into()); }
            if case.inputs.iter().any(|i| i.kind == 4) { a.coverage.insert("clock_diff".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_aq_once_lease::run_ca(&case, crate::cogs_aq_once_lease::CaMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_aq_once_lease::ca_witness_case());
    let modes = crate::cogs_aq_once_lease::CA_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_aq_once_lease::run_ca(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_aq_once_lease::run_ca(c, crate::cogs_aq_once_lease::CaMut::Clean),
            crate::cogs_aq_once_lease::run_ca(c, crate::cogs_aq_once_lease::CaMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogs_aq_once_lease", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_rf_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<RfCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_resolve_fallthrough", seed, budget), rf_gen(), |case: RfCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.p0 {
                    0 => "chip_ok".into(),
                    1 => "chip_short".into(),
                    2 => "chip_error".into(),
                    3 => "chip_timeout".into(),
                    4 => "chip_enodev".into(),
                    5 => "chip_ebusy".into(),
                    _ => "chip_none".into(),
                });
                a.coverage.insert(match inp.p1 {
                    0 => "udp_ok".into(),
                    1 => "udp_trunc".into(),
                    2 => "udp_enodev".into(),
                    _ => "udp_deadline".into(),
                });
                a.coverage.insert(match inp.p2 {
                    0 => "name".into(),
                    1 => "literal".into(),
                    2 => "hosts".into(),
                    3 => "empty".into(),
                    _ => "overlong".into(),
                });
                if inp.p3 == 1 {
                    a.coverage.insert("gw".into());
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_resolve_fallthrough::run_rf(&case, crate::cogs_resolve_fallthrough::RfMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_resolve_fallthrough::rf_witness_case());
    let modes = crate::cogs_resolve_fallthrough::RF_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_resolve_fallthrough::run_rf(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_resolve_fallthrough::run_rf(c, crate::cogs_resolve_fallthrough::RfMut::Clean),
            crate::cogs_resolve_fallthrough::run_rf(c, crate::cogs_resolve_fallthrough::RfMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogs_resolve_fallthrough", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_ps_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PsCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_phasec_stepb_contract", seed, budget), ps_gen(), |case: PsCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "bench_step_b".into(),
                    1 => "image_six_callers".into(),
                    _ => "needles_append".into(),
                });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_phasec_stepb_contract::run_ps_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_phasec_stepb_contract::ps_witness_case());
    let modes = crate::cogs_phasec_stepb_contract::PS_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_phasec_stepb_contract::run_ps(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_phasec_stepb_contract::run_ps(c, crate::cogs_phasec_stepb_contract::PsMut::Clean),
            crate::cogs_phasec_stepb_contract::run_ps(c, crate::cogs_phasec_stepb_contract::PsMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogs_phasec_stepb_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_bc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<BcCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_bench_cmd_audit_contract", seed, budget), bc_gen(), |case: BcCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "classify_summary".into(),
                    1 => "exit_guards".into(),
                    _ => "report_shape".into(),
                });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::bench_cmd_audit_contract::run_bc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::bench_cmd_audit_contract::bc_witness_case());
    let modes = crate::bench_cmd_audit_contract::BC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::bench_cmd_audit_contract::run_bc(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::bench_cmd_audit_contract::run_bc(c, crate::bench_cmd_audit_contract::BcMut::Clean),
            crate::bench_cmd_audit_contract::run_bc(c, crate::bench_cmd_audit_contract::BcMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("bench_cmd_audit_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_vf_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<VfCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_vfs_mount_fallback", seed, budget), vf_gen(), |case: VfCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.p2 {
                    0 | 1 => "root_family".into(),
                    2..=6 => "mnt_family".into(),
                    7..=11 => "home_family".into(),
                    12 | 13 => "relative_and_case".into(),
                    _ => "nested_family".into(),
                });
                if matches!(inp.p2, 2 | 3 | 4) && inp.p0 == 0 {
                    a.coverage.insert("mnt_unmounted_fallback".into());
                }
                if matches!(inp.p2, 7 | 8 | 9) && inp.p1 == 0 {
                    a.coverage.insert("home_unmounted_fallback".into());
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::vfs_mount_fallback::run_vf_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::vfs_mount_fallback::vf_witness_case());
    let modes = crate::vfs_mount_fallback::VF_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::vfs_mount_fallback::run_vf(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::vfs_mount_fallback::run_vf(c, crate::vfs_mount_fallback::VfMut::Clean),
            crate::vfs_mount_fallback::run_vf(c, crate::vfs_mount_fallback::VfMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("vfs_mount_fallback", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_vb_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<VbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_verbose_boot_rc_conf", seed, budget), vb_gen(), |case: VbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                if inp.kind == 0 {
                    a.coverage.insert("rc_conf_parse".into());
                } else {
                    a.coverage.insert("pd_mount_metadata".into());
                    if inp.p1 == 0x53 || inp.p2 == 0xFF {
                        a.coverage.insert("metadata_edge".into());
                    }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::verbose_boot_rc_conf::run_vb_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::verbose_boot_rc_conf::vb_witness_case());
    let modes = crate::verbose_boot_rc_conf::VB_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::verbose_boot_rc_conf::run_vb(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::verbose_boot_rc_conf::run_vb(c, crate::verbose_boot_rc_conf::VbMut::Clean),
            crate::verbose_boot_rc_conf::run_vb(c, crate::verbose_boot_rc_conf::VbMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("verbose_boot_rc_conf", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_xm_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<XmCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2xterm_mock_x11_spans", seed, budget), xm_gen(), |case: XmCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(if inp.kind == 0 { "span_assembly".into() } else { "exit_trigger".into() });
                if inp.kind == 0 && inp.p6 == 1 {
                    a.coverage.insert("spans_out_of_order".into());
                }
                if inp.kind == 1 && inp.p3 == 1 {
                    a.coverage.insert("incomplete_marker".into());
                }
                if inp.kind == 1 && inp.p2 == 1 {
                    a.coverage.insert("row_one_trigger".into());
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2xterm_mock_x11_spans::run_xm_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2xterm_mock_x11_spans::xm_witness_case());
    let modes = crate::a2xterm_mock_x11_spans::XM_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2xterm_mock_x11_spans::run_xm(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2xterm_mock_x11_spans::run_xm(c, crate::a2xterm_mock_x11_spans::XmMut::Clean),
            crate::a2xterm_mock_x11_spans::run_xm(c, crate::a2xterm_mock_x11_spans::XmMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2xterm_mock_x11_spans", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_anc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AncCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_ansi_color_remote", seed, budget), anc_gen(), |case: AncCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "a2xterm_sgr".into(),
                    1 => "color_gate_resolve".into(),
                    2 => "color_gate_parse".into(),
                    _ => "alloc_color".into(),
                });
                if inp.kind == 0 && inp.p5 == 1 {
                    a.coverage.insert("empty_sgr_reset".into());
                }
                if inp.kind == 1 && inp.p0 == 0 && inp.p3 == 1 {
                    a.coverage.insert("no_color_blocks_auto".into());
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::ansi_color_remote::run_anc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::ansi_color_remote::anc_witness_case());
    let modes = crate::ansi_color_remote::ANC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::ansi_color_remote::run_anc(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::ansi_color_remote::run_anc(c, crate::ansi_color_remote::AncMut::Clean),
            crate::ansi_color_remote::run_anc(c, crate::ansi_color_remote::AncMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("ansi_color_remote", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_tpc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<TpcCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_top_coproc_panel", seed, budget), tpc_gen(), |case: TpcCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "panel_fixed_rows".into(),
                    1 => "panel_net_row".into(),
                    2 => "cogs_row".into(),
                    3 => "cogs_detail_row".into(),
                    4 => "status_parse".into(),
                    _ => "top_fixture".into(),
                });
                if inp.kind == 5 && inp.p1 == 0 {
                    a.coverage.insert(match inp.p0 {
                        0 => "fixture_present".into(),
                        1 => "fixture_absent".into(),
                        2 => "fixture_busy".into(),
                        3 => "fixture_timeout".into(),
                        _ => "fixture_noop3".into(),
                    });
                }
                if inp.kind == 0 && inp.p0 == 0 && inp.p1 == 1 {
                    a.coverage.insert("hw_map_absent".into());
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::top_coproc_panel::run_tpc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::top_coproc_panel::tpc_witness_case());
    let modes = crate::top_coproc_panel::TPC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::top_coproc_panel::run_tpc(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::top_coproc_panel::run_tpc(c, crate::top_coproc_panel::TpcMut::Clean),
            crate::top_coproc_panel::run_tpc(c, crate::top_coproc_panel::TpcMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("top_coproc_panel", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wsb_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WsbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wozix_ssh_bridge", seed, budget), wsb_gen(), |case: WsbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "ssh_auth_gate".into(),
                    1 => "private_target_guard".into(),
                    2 => "naws_framing".into(),
                    3 => "session_slot_cap".into(),
                    4 => "bridge_gates".into(),
                    5 => "json_audit_log".into(),
                    _ => "byte_transforms".into(),
                });
                if inp.kind == 4 && inp.p0 == 0 {
                    a.coverage.insert("public_target_refused".into());
                }
                if inp.kind == 3 && inp.p0 > 0 && inp.p2 != 0 {
                    a.coverage.insert("stale_slot_reclaim".into());
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wozix_ssh_bridge::run_wsb_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wozix_ssh_bridge::wsb_witness_case());
    let modes = crate::wozix_ssh_bridge::WSB_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wozix_ssh_bridge::run_wsb(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wozix_ssh_bridge::run_wsb(c, crate::wozix_ssh_bridge::WsbMut::Clean),
            crate::wozix_ssh_bridge::run_wsb(c, crate::wozix_ssh_bridge::WsbMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("wozix_ssh_bridge", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_crt_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CrtCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_crtblank_screensaver", seed, budget), crt_gen(), |case: CrtCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "parse_seconds".into(),
                    1 => "argv_parse".into(),
                    2 => "bouncing_mover".into(),
                    3 => "escape_sequences".into(),
                    _ => "idle_deadline".into(),
                });
                if inp.kind == 2 && inp.p1 == 40 {
                    a.coverage.insert("mover_40col".into());
                }
                if inp.kind == 3 && inp.p0 == 1 {
                    a.coverage.insert("mousetext_glyph".into());
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::crtblank_screensaver::run_crt_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::crtblank_screensaver::crt_witness_case());
    let modes = crate::crtblank_screensaver::CRT_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::crtblank_screensaver::run_crt(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::crtblank_screensaver::run_crt(c, crate::crtblank_screensaver::CrtMut::Clean),
            crate::crtblank_screensaver::run_crt(c, crate::crtblank_screensaver::CrtMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("crtblank_screensaver", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_lsc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<LscCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_lsslot_cleanroom_sigs", seed, budget), lsc_gen(), |case: LscCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "rom_classify".into(),
                    1 => "softsp_tag".into(),
                    2 => "cogs_samples".into(),
                    3 => "label_precedence".into(),
                    4 => "top_slot_names".into(),
                    5 => "nsc_bcd_valid".into(),
                    6 => "crc_pico2_page".into(),
                    _ => "probe_gates".into(),
                });
                if inp.kind == 3 && inp.p3 == 1 {
                    a.coverage.insert("cogs_precedence".into());
                }
                if inp.kind == 7 && inp.p0 == 1 {
                    a.coverage.insert("internal_rom_gates".into());
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::lsslot_cleanroom_sigs::run_lsc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::lsslot_cleanroom_sigs::lsc_witness_case());
    let modes = crate::lsslot_cleanroom_sigs::LSC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::lsslot_cleanroom_sigs::run_lsc(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::lsslot_cleanroom_sigs::run_lsc(c, crate::lsslot_cleanroom_sigs::LscMut::Clean),
            crate::lsslot_cleanroom_sigs::run_lsc(c, crate::lsslot_cleanroom_sigs::LscMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("lsslot_cleanroom_sigs", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_cbg_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CbgCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_crtblank_color_gate", seed, budget), cbg_gen(), |case: CbgCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "saver_loop".into(),
                    1 => "color_gate_resolve".into(),
                    2 => "color_gate_parse".into(),
                    _ => "escape_sequences".into(),
                });
                if inp.kind == 0 && inp.p1 == 1 {
                    a.coverage.insert("immediate_saver".into());
                }
                if inp.kind == 0 && inp.p5 == 5 {
                    a.coverage.insert("signal_stop".into());
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::crtblank_color_gate::run_cbg_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::crtblank_color_gate::cbg_witness_case());
    let modes = crate::crtblank_color_gate::CBG_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::crtblank_color_gate::run_cbg(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::crtblank_color_gate::run_cbg(c, crate::crtblank_color_gate::CbgMut::Clean),
            crate::crtblank_color_gate::run_cbg(c, crate::crtblank_color_gate::CbgMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("crtblank_color_gate", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_asl_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AslCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2xterm_sgr_lc_overlay", seed, budget), asl_gen(), |case: AslCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "sgr_feed".into(),
                    1 => "malformed_csi".into(),
                    _ => "heap_wrap_guard".into(),
                });
                if inp.kind == 0 && (inp.p5 == 1 || inp.p5 == 2) {
                    a.coverage.insert("sgr_reset_suffix".into());
                }
                if inp.kind == 2 && inp.p2 == 1 {
                    a.coverage.insert("wrapped_allocating".into());
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2xterm_sgr_lc_overlay::run_asl_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2xterm_sgr_lc_overlay::asl_witness_case());
    let modes = crate::a2xterm_sgr_lc_overlay::ASL_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2xterm_sgr_lc_overlay::run_asl(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2xterm_sgr_lc_overlay::run_asl(c, crate::a2xterm_sgr_lc_overlay::AslMut::Clean),
            crate::a2xterm_sgr_lc_overlay::run_asl(c, crate::a2xterm_sgr_lc_overlay::AslMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2xterm_sgr_lc_overlay", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_dct_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<DctCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_dead_code_trampolines", seed, budget), dct_gen(), |case: DctCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => match inp.p3 {
                        0 => "routine_call".into(),
                        1 | 2 => "tramp_sym".into(),
                        3 => "tramp_addr".into(),
                        4 | 5 => "tramp_not_rooted".into(),
                        _ => "tramp_comment_sep".into(),
                    },
                    1 => "vector_root".into(),
                    2 => "dispatch_root".into(),
                    3 => "cell_root".into(),
                    _ => "bank1_extra".into(),
                });
                if inp.kind == 0 && inp.p4 == 1 {
                    a.coverage.insert("allowlisted_ins".into());
                }
                if inp.kind == 0 && inp.p4 == 2 {
                    a.coverage.insert("retired_byedet".into());
                }
                if inp.kind == 0 && inp.p5 == 1 {
                    a.coverage.insert("fall_through".into());
                }
                if inp.kind == 0 && inp.p7 & 1 == 1 {
                    a.coverage.insert("comment_mention".into());
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::dead_code_trampolines::run_dct_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::dead_code_trampolines::dct_witness_case());
    let modes = crate::dead_code_trampolines::DCT_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::dead_code_trampolines::run_dct(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::dead_code_trampolines::run_dct(c, crate::dead_code_trampolines::DctMut::Clean),
            crate::dead_code_trampolines::run_dct(c, crate::dead_code_trampolines::DctMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("dead_code_trampolines", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_rc3_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<Rc3Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_rc3_p0_fixes", seed, budget), rc3_gen(), |case: Rc3Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("cogs_engine_op".into()); }
                    1 => { a.coverage.insert("cogs_lease_op".into()); }
                    _ => {
                        a.coverage.insert("inetd_conf".into());
                        a.coverage.insert(if inp.p0 > 1200 {
                            "inetd_header_gt1200".into()
                        } else if inp.p0 > 0 {
                            "inetd_header".into()
                        } else {
                            "inetd_no_header".into()
                        });
                        if inp.p2 == 1 {
                            a.coverage.insert("inetd_highbit".into());
                        }
                        if inp.p3 > 0 {
                            a.coverage.insert("inetd_cr_eol".into());
                        }
                    }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::rc3_p0_fixes::run_rc3_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::rc3_p0_fixes::rc3_witness_case());
    let modes = crate::rc3_p0_fixes::RC3_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::rc3_p0_fixes::run_rc3(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::rc3_p0_fixes::run_rc3(c, crate::rc3_p0_fixes::Rc3Mut::Clean),
            crate::rc3_p0_fixes::run_rc3(c, crate::rc3_p0_fixes::Rc3Mut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("rc3_p0_fixes", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_cab_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CabCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_crt_auto_blank_contract", seed, budget), cab_gen(), |case: CabCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("crt_parse".into()); }
                    1 => { a.coverage.insert("crt_scan".into()); }
                    2 => { a.coverage.insert("crt_console_gate".into()); }
                    3 => { a.coverage.insert("crt_deadline".into()); }
                    4 => { a.coverage.insert("crt_prompt_tail".into()); }
                    _ => { a.coverage.insert("crt_should_blank".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::crt_auto_blank::run_cab_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::crt_auto_blank::cab_witness_case());
    let modes = crate::crt_auto_blank::CAB_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::crt_auto_blank::run_cab(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::crt_auto_blank::run_cab(c, crate::crt_auto_blank::CabMut::Clean),
            crate::crt_auto_blank::run_cab(c, crate::crt_auto_blank::CabMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("crt_auto_blank_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_xt_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<XtCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_xport_lifetime_contract", seed, budget), xt_gen(), |case: XtCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("xt_default_identity".into()); }
                    1 => { a.coverage.insert("xt_open_lifetime".into()); }
                    2 => { a.coverage.insert("xt_port_xport_copy".into()); }
                    3 => { a.coverage.insert("xt_aq_open_store".into()); }
                    _ => { a.coverage.insert("xt_submit_after_pop".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_xport_lifetime::run_xt_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_xport_lifetime::xt_witness_case());
    let modes = crate::cogs_xport_lifetime::XT_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_xport_lifetime::run_xt(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_xport_lifetime::run_xt(c, crate::cogs_xport_lifetime::XtMut::Clean),
            crate::cogs_xport_lifetime::run_xt(c, crate::cogs_xport_lifetime::XtMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogs_xport_lifetime_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_ot_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<OtCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_oft_tag_ksock_pty_contract", seed, budget), ot_gen(), |case: OtCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("ot_tag_value".into()); }
                    1 => {
                        a.coverage.insert(match inp.p0 { 0 => "ot_read_route".into(), 1 => "ot_write_route".into(), 2 => "ot_poll_route".into(), 3 => "ot_inc_route".into(), _ => "ot_dec_route".into() });
                    }
                    2 => { a.coverage.insert("ot_tag_uniqueness".into()); }
                    _ => { a.coverage.insert("ot_abi_stage_tag".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::oft_tag_ksock_pty::run_ot_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::oft_tag_ksock_pty::ot_witness_case());
    let modes = crate::oft_tag_ksock_pty::OT_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::oft_tag_ksock_pty::run_ot(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::oft_tag_ksock_pty::run_ot(c, crate::oft_tag_ksock_pty::OtMut::Clean),
            crate::oft_tag_ksock_pty::run_ot(c, crate::oft_tag_ksock_pty::OtMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("oft_tag_ksock_pty_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_hn_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<HnCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_xport_lifetime_harness_contract", seed, budget), hn_gen(), |case: HnCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("hn_host_test".into()); }
                    1 => { a.coverage.insert("hn_asan_runner".into()); }
                    _ => { a.coverage.insert("hn_production_bind".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_xport_lifetime_harness::run_hn_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_xport_lifetime_harness::hn_witness_case());
    let modes = crate::cogs_xport_lifetime_harness::HN_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_xport_lifetime_harness::run_hn(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_xport_lifetime_harness::run_hn(c, crate::cogs_xport_lifetime_harness::HnMut::Clean),
            crate::cogs_xport_lifetime_harness::run_hn(c, crate::cogs_xport_lifetime_harness::HnMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogs_xport_lifetime_harness_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_cw_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CwCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_crt_auto_blank_wake_contract", seed, budget), cw_gen(), |case: CwCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("cw_wake_probes".into()); }
                    1 => { a.coverage.insert("cw_env_precedence".into()); }
                    _ => { a.coverage.insert("cw_wake_sequence".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::crt_auto_blank_wake::run_cw_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::crt_auto_blank_wake::cw_witness_case());
    let modes = crate::crt_auto_blank_wake::CW_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::crt_auto_blank_wake::run_cw(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::crt_auto_blank_wake::run_cw(c, crate::crt_auto_blank_wake::CwMut::Clean),
            crate::crt_auto_blank_wake::run_cw(c, crate::crt_auto_blank_wake::CwMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("crt_auto_blank_wake_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_psp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PspCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_pty_sync_ptmp_contract", seed, budget), psp_gen(), |case: PspCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("psp_save_restore_order".into()); }
                    1 => { a.coverage.insert("psp_inherit_model".into()); }
                    _ => { a.coverage.insert("psp_harness_wiring".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::pty_sync_ptmp::run_psp_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::pty_sync_ptmp::psp_witness_case());
    let modes = crate::pty_sync_ptmp::PSP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::pty_sync_ptmp::run_psp(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::pty_sync_ptmp::run_psp(c, crate::pty_sync_ptmp::PspMut::Clean),
            crate::pty_sync_ptmp::run_psp(c, crate::pty_sync_ptmp::PspMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("pty_sync_ptmp_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_pcg_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PcgCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_ptmp_clobber_guard_contract", seed, budget), pcg_gen(), |case: PcgCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("pcg_shape_verdict".into()); }
                    1 => { a.coverage.insert("pcg_script_probes".into()); }
                    _ => { a.coverage.insert("pcg_wiring_probes".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::ptmp_clobber_guard::run_pcg_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::ptmp_clobber_guard::pcg_witness_case());
    let modes = crate::ptmp_clobber_guard::PCG_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::ptmp_clobber_guard::run_pcg(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::ptmp_clobber_guard::run_pcg(c, crate::ptmp_clobber_guard::PcgMut::Clean),
            crate::ptmp_clobber_guard::run_pcg(c, crate::ptmp_clobber_guard::PcgMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("ptmp_clobber_guard_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_otp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<OtpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_oft_tags_and_poll_gate_contract", seed, budget), otp_gen(), |case: OtpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("otp_tag_scan".into()); }
                    1 => { a.coverage.insert("otp_poll_gate".into()); }
                    _ => { a.coverage.insert("otp_script_wiring".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::oft_tags_poll_gate::run_otp_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::oft_tags_poll_gate::otp_witness_case());
    let modes = crate::oft_tags_poll_gate::OTP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::oft_tags_poll_gate::run_otp(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::oft_tags_poll_gate::run_otp(c, crate::oft_tags_poll_gate::OtpMut::Clean),
            crate::oft_tags_poll_gate::run_otp(c, crate::oft_tags_poll_gate::OtpMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("oft_tags_and_poll_gate_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_idr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<IdrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_inetd_disconnect_relisten_contract", seed, budget), idr_gen(), |case: IdrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("idr_child_terminate".into()); }
                    1 => { a.coverage.insert("idr_relisten".into()); }
                    _ => { a.coverage.insert("idr_anchor_probes".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::inetd_disconnect_relisten::run_idr_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::inetd_disconnect_relisten::idr_witness_case());
    let modes = crate::inetd_disconnect_relisten::IDR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::inetd_disconnect_relisten::run_idr(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::inetd_disconnect_relisten::run_idr(c, crate::inetd_disconnect_relisten::IdrMut::Clean),
            crate::inetd_disconnect_relisten::run_idr(c, crate::inetd_disconnect_relisten::IdrMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("inetd_disconnect_relisten_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_afb_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AfbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2prof_folded_and_buildvcs_contract", seed, budget), afb_gen(), |case: AfbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("afb_folded_export".into()); }
                    1 => { a.coverage.insert("afb_buildvcs_scan".into()); }
                    _ => { a.coverage.insert("afb_cli_roundtrip".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2prof_folded_buildvcs::run_afb_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2prof_folded_buildvcs::afb_witness_case());
    let modes = crate::a2prof_folded_buildvcs::AFB_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2prof_folded_buildvcs::run_afb(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2prof_folded_buildvcs::run_afb(c, crate::a2prof_folded_buildvcs::AfbMut::Clean),
            crate::a2prof_folded_buildvcs::run_afb(c, crate::a2prof_folded_buildvcs::AfbMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("a2prof_folded_and_buildvcs_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_poe_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PoeCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_pty_open_exclusivity_contract", seed, budget), poe_gen(), |case: PoeCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("poe_open_decision".into()); }
                    1 => { a.coverage.insert("poe_checker_regression".into()); }
                    _ => { a.coverage.insert("poe_sim_bridge".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::pty_open_exclusivity::run_poe_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::pty_open_exclusivity::poe_witness_case());
    let modes = crate::pty_open_exclusivity::POE_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::pty_open_exclusivity::run_poe(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::pty_open_exclusivity::run_poe(c, crate::pty_open_exclusivity::PoeMut::Clean),
            crate::pty_open_exclusivity::run_poe(c, crate::pty_open_exclusivity::PoeMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("pty_open_exclusivity_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_ima_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<ImaCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_inetd_multisession_and_pty_audit_contract", seed, budget), ima_gen(), |case: ImaCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("ima_pty_allocator".into()); }
                    1 => { a.coverage.insert("ima_hello_crlf_sim".into()); }
                    _ => { a.coverage.insert("ima_fail_closed".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::inetd_multisession_pty_audit::run_ima_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::inetd_multisession_pty_audit::ima_witness_case());
    let modes = crate::inetd_multisession_pty_audit::IMA_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::inetd_multisession_pty_audit::run_ima(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::inetd_multisession_pty_audit::run_ima(c, crate::inetd_multisession_pty_audit::ImaMut::Clean),
            crate::inetd_multisession_pty_audit::run_ima(c, crate::inetd_multisession_pty_audit::ImaMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("inetd_multisession_and_pty_audit_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_bpb_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<BpbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_bulkio_page_bound_and_bench_contract", seed, budget), bpb_gen(), |case: BpbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("bpb_copy_window".into()); }
                    1 => { a.coverage.insert("bpb_bench_repair".into()); }
                    _ => { a.coverage.insert("bpb_driver_seeds".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::bulkio_page_bound::run_bpb_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::bulkio_page_bound::bpb_witness_case());
    let modes = crate::bulkio_page_bound::BPB_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::bulkio_page_bound::run_bpb(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::bulkio_page_bound::run_bpb(c, crate::bulkio_page_bound::BpbMut::Clean),
            crate::bulkio_page_bound::run_bpb(c, crate::bulkio_page_bound::BpbMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("bulkio_page_bound_and_bench_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_mfr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MfrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_msh_fork_lc_reload_and_stage_runner_contract", seed, budget), mfr_gen(), |case: MfrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("mfr_reload_resolution".into()); }
                    1 => { a.coverage.insert("mfr_stage_runner".into()); }
                    _ => { a.coverage.insert("mfr_audit_contract".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::msh_fork_lc_reload::run_mfr_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::msh_fork_lc_reload::mfr_witness_case());
    let modes = crate::msh_fork_lc_reload::MFR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::msh_fork_lc_reload::run_mfr(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::msh_fork_lc_reload::run_mfr(c, crate::msh_fork_lc_reload::MfrMut::Clean),
            crate::msh_fork_lc_reload::run_mfr(c, crate::msh_fork_lc_reload::MfrMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("msh_fork_lc_reload_and_stage_runner_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_per_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PerCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_pty_open_exclusivity_and_inetd_reaccept_contract", seed, budget), per_gen(), |case: PerCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                match inp.kind {
                    0 => { a.coverage.insert("per_allocator_sequence".into()); }
                    1 => { a.coverage.insert("per_checker_regression".into()); }
                    _ => { a.coverage.insert("per_reaccept_proof".into()); }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::pty_exclusivity_reaccept::run_per_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::pty_exclusivity_reaccept::per_witness_case());
    let modes = crate::pty_exclusivity_reaccept::PER_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::pty_exclusivity_reaccept::run_per(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::pty_exclusivity_reaccept::run_per(c, crate::pty_exclusivity_reaccept::PerMut::Clean),
            crate::pty_exclusivity_reaccept::run_per(c, crate::pty_exclusivity_reaccept::PerMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("pty_open_exclusivity_and_inetd_reaccept_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_msp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MspCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_mshwrap_poll_16bit_clamp_contract", seed, budget), msp_gen(), |case: MspCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "msp_poll_sequence".into(), 1 => "msp_callsite_proof".into(), _ => "msp_checker_guard".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::mshwrap_poll_clamp::run_msp_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::mshwrap_poll_clamp::msp_witness_case());
    let modes = crate::mshwrap_poll_clamp::MSP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::mshwrap_poll_clamp::run_msp(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::mshwrap_poll_clamp::run_msp(c, crate::mshwrap_poll_clamp::MspMut::Clean),
            crate::mshwrap_poll_clamp::run_msp(c, crate::mshwrap_poll_clamp::MspMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("mshwrap_poll_16bit_clamp_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wsp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WspCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_rp2350_bsp_contract", seed, budget), wsp_gen(), |case: WspCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wsp_crc_chain".into(), 1 => "wsp_framing_gate".into(), 2 => "wsp_ring_ops".into(), _ => "wsp_board_guard".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_rp2350_bsp_contract::run_wsp_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_rp2350_bsp_contract::wsp_witness_case());
    let modes = crate::wpu_rp2350_bsp_contract::WSP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_rp2350_bsp_contract::run_wsp(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_rp2350_bsp_contract::run_wsp(c, crate::wpu_rp2350_bsp_contract::WspMut::Clean),
            crate::wpu_rp2350_bsp_contract::run_wsp(c, crate::wpu_rp2350_bsp_contract::WspMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_rp2350_bsp_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wfb_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WfbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_fpga_bus_trace_contract", seed, budget), wfb_gen(), |case: WfbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wfb_capture_policy".into(), 1 => "wfb_trace_codec".into(), 2 => "wfb_budget_passive".into(), _ => "wfb_replay_stats".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_fpga_bus_trace_contract::run_wfb_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_fpga_bus_trace_contract::wfb_witness_case());
    let modes = crate::wpu_fpga_bus_trace_contract::WFB_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_fpga_bus_trace_contract::run_wfb(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_fpga_bus_trace_contract::run_wfb(c, crate::wpu_fpga_bus_trace_contract::WfbMut::Clean),
            crate::wpu_fpga_bus_trace_contract::run_wfb(c, crate::wpu_fpga_bus_trace_contract::WfbMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_fpga_bus_trace_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wrt_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WrtCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_offload_runtime_contract", seed, budget), wrt_gen(), |case: WrtCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wrt_header_abi".into(), 1 => "wrt_verifier".into(), _ => "wrt_vm".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_offload_runtime_contract::run_wrt_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_offload_runtime_contract::wrt_witness_case());
    let modes = crate::wpu_offload_runtime_contract::WRT_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_offload_runtime_contract::run_wrt(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_offload_runtime_contract::run_wrt(c, crate::wpu_offload_runtime_contract::WrtMut::Clean),
            crate::wpu_offload_runtime_contract::run_wrt(c, crate::wpu_offload_runtime_contract::WrtMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_offload_runtime_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_mri_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MriCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_maux_rescue_image_contract", seed, budget), mri_gen(), |case: MriCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "mri_builder".into(), 1 => "mri_host_suite".into(), _ => "mri_manifest".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::maux_rescue_image_contract::run_mri_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::maux_rescue_image_contract::mri_witness_case());
    let modes = crate::maux_rescue_image_contract::MRI_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::maux_rescue_image_contract::run_mri(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::maux_rescue_image_contract::run_mri(c, crate::maux_rescue_image_contract::MriMut::Clean),
            crate::maux_rescue_image_contract::run_mri(c, crate::maux_rescue_image_contract::MriMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("maux_rescue_image_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wao_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WaoCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpuasm_and_wpuctl_file_offload_contract", seed, budget), wao_gen(), |case: WaoCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wao_header".into(), 1 => "wao_dis_gates".into(), 2 => "wao_file_bounds".into(), _ => "wao_misc".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpuasm_wpuctl_file_offload::run_wao_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpuasm_wpuctl_file_offload::wao_witness_case());
    let modes = crate::wpuasm_wpuctl_file_offload::WAO_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpuasm_wpuctl_file_offload::run_wao(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpuasm_wpuctl_file_offload::run_wao(c, crate::wpuasm_wpuctl_file_offload::WaoMut::Clean),
            crate::wpuasm_wpuctl_file_offload::run_wao(c, crate::wpuasm_wpuctl_file_offload::WaoMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpuasm_and_wpuctl_file_offload_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_pnc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PncCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_pdos_neg_cache_contract", seed, budget), pnc_gen(), |case: PncCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "pnc_cache_seq".into(), 1 => "pnc_invalidation".into(), 2 => "pnc_size_margin".into(), _ => "pnc_eviction".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::pdos_neg_cache::run_pnc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::pdos_neg_cache::pnc_witness_case());
    let modes = crate::pdos_neg_cache::PNC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::pdos_neg_cache::run_pnc(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::pdos_neg_cache::run_pnc(c, crate::pdos_neg_cache::PncMut::Clean),
            crate::pdos_neg_cache::run_pnc(c, crate::pdos_neg_cache::PncMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("pdos_neg_cache_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_am2_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<Am2Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2mux_phase2_detach_reattach_contract", seed, budget), am2_gen(), |case: Am2Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "am2_prefix".into(), 1 => "am2_windows_tail".into(), 2 => "am2_session_record".into(), _ => "am2_handshake_guest".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2mux_phase2_detach_reattach::run_am2_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2mux_phase2_detach_reattach::am2_witness_case());
    let modes = crate::a2mux_phase2_detach_reattach::AM2_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2mux_phase2_detach_reattach::run_am2(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2mux_phase2_detach_reattach::run_am2(c, crate::a2mux_phase2_detach_reattach::Am2Mut::Clean),
            crate::a2mux_phase2_detach_reattach::run_am2(c, crate::a2mux_phase2_detach_reattach::Am2Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("a2mux_phase2_detach_reattach_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wrv_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WrvCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_runtime_verifier_contract", seed, budget), wrv_gen(), |case: WrvCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wrv_format".into(), 1 => "wrv_verify".into(), 2 => "wrv_imports".into(), _ => "wrv_vm".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_runtime_verifier::run_wrv_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_runtime_verifier::wrv_witness_case());
    let modes = crate::wpu_runtime_verifier::WRV_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_runtime_verifier::run_wrv(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_runtime_verifier::run_wrv(c, crate::wpu_runtime_verifier::WrvMut::Clean),
            crate::wpu_runtime_verifier::run_wrv(c, crate::wpu_runtime_verifier::WrvMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_runtime_verifier_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wtw_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WtwCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_trace_wsp_and_wpuctl_contract", seed, budget), wtw_gen(), |case: WtwCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wtw_arm_decode".into(), 1 => "wtw_drain".into(), 2 => "wtw_status_header".into(), _ => "wtw_types".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_trace_wsp_and_wpuctl::run_wtw_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_trace_wsp_and_wpuctl::wtw_witness_case());
    let modes = crate::wpu_trace_wsp_and_wpuctl::WTW_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_trace_wsp_and_wpuctl::run_wtw(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_trace_wsp_and_wpuctl::run_wtw(c, crate::wpu_trace_wsp_and_wpuctl::WtwMut::Clean),
            crate::wpu_trace_wsp_and_wpuctl::run_wtw(c, crate::wpu_trace_wsp_and_wpuctl::WtwMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_trace_wsp_and_wpuctl_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wps_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WpsCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_pack_and_slots_contract", seed, budget), wps_gen(), |case: WpsCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wps_build".into(), 1 => "wps_bad_fixtures".into(), 2 => "wps_slots".into(), _ => "wps_bench_refmod".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_pack_and_slots::run_wps_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_pack_and_slots::wps_witness_case());
    let modes = crate::wpu_pack_and_slots::WPS_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_pack_and_slots::run_wps(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_pack_and_slots::run_wps(c, crate::wpu_pack_and_slots::WpsMut::Clean),
            crate::wpu_pack_and_slots::run_wps(c, crate::wpu_pack_and_slots::WpsMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_pack_and_slots_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wmx_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WmxCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_multiframe_exec_contract", seed, budget), wmx_gen(), |case: WmxCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wmx_begin".into(), 1 => "wmx_sequence".into(), 2 => "wmx_client_boundary".into(), _ => "wmx_input_len".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_multiframe_exec::run_wmx_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_multiframe_exec::wmx_witness_case());
    let modes = crate::wpu_multiframe_exec::WMX_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_multiframe_exec::run_wmx(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_multiframe_exec::run_wmx(c, crate::wpu_multiframe_exec::WmxMut::Clean),
            crate::wpu_multiframe_exec::run_wmx(c, crate::wpu_multiframe_exec::WmxMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_multiframe_exec_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_am4_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<Am4Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2mux_phase34_lifecycle_and_geom_contract", seed, budget), am4_gen(), |case: Am4Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "am4_geom".into(), 1 => "am4_title".into(), 2 => "am4_record".into(), _ => "am4_guest".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2mux_phase34_lifecycle_and_geom::run_am4_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2mux_phase34_lifecycle_and_geom::am4_witness_case());
    let modes = crate::a2mux_phase34_lifecycle_and_geom::AM4_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2mux_phase34_lifecycle_and_geom::run_am4(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2mux_phase34_lifecycle_and_geom::run_am4(c, crate::a2mux_phase34_lifecycle_and_geom::Am4Mut::Clean),
            crate::a2mux_phase34_lifecycle_and_geom::run_am4(c, crate::a2mux_phase34_lifecycle_and_geom::Am4Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("a2mux_phase34_lifecycle_and_geom_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wxr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WxrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_exec_read_4k_output_contract", seed, budget), wxr_gen(), |case: WxrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wxr_read".into(), 1 => "wxr_bounds".into(), 2 => "wxr_masks".into(), _ => "wxr_client".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_exec_read_4k_output::run_wxr_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_exec_read_4k_output::wxr_witness_case());
    let modes = crate::wpu_exec_read_4k_output::WXR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_exec_read_4k_output::run_wxr(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_exec_read_4k_output::run_wxr(c, crate::wpu_exec_read_4k_output::WxrMut::Clean),
            crate::wpu_exec_read_4k_output::run_wxr(c, crate::wpu_exec_read_4k_output::WxrMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_exec_read_4k_output_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_pic_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PicCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_w5100_ipraw_icmp_ping_contract", seed, budget), pic_gen(), |case: PicCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "pic_k0".into(), 1 => "pic_k1".into(), 2 => "pic_k2".into(), _ => "pic_k3".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::w5100_ipraw_icmp_ping::run_pic_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::w5100_ipraw_icmp_ping::pic_witness_case());
    let modes = crate::w5100_ipraw_icmp_ping::PIC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::w5100_ipraw_icmp_ping::run_pic(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::w5100_ipraw_icmp_ping::run_pic(c, crate::w5100_ipraw_icmp_ping::PicMut::Clean),
            crate::w5100_ipraw_icmp_ping::run_pic(c, crate::w5100_ipraw_icmp_ping::PicMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("w5100_ipraw_icmp_ping_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_rle_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<RleCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_rle_4k_staged_exec_contract", seed, budget), rle_gen(), |case: RleCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "rle_k0".into(), 1 => "rle_k1".into(), 2 => "rle_k2".into(), _ => "rle_k3".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_rle_4k_staged_exec::run_rle_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_rle_4k_staged_exec::rle_witness_case());
    let modes = crate::wpu_rle_4k_staged_exec::RLE_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_rle_4k_staged_exec::run_rle(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_rle_4k_staged_exec::run_rle(c, crate::wpu_rle_4k_staged_exec::RleMut::Clean),
            crate::wpu_rle_4k_staged_exec::run_rle(c, crate::wpu_rle_4k_staged_exec::RleMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_rle_4k_staged_exec_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_mrs_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MRSCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_maux_resolve_clients_contract", seed, budget), mrs_gen(), |case: MRSCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "mrs_k0".into(), 1 => "mrs_k1".into(), 2 => "mrs_k2".into(), _ => "mrs_k3".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::maux_resolve_clients::run_mrs_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::maux_resolve_clients::mrs_witness_case());
    let modes = crate::maux_resolve_clients::MRS_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::maux_resolve_clients::run_mrs(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::maux_resolve_clients::run_mrs(c, crate::maux_resolve_clients::MrsMut::Clean),
            crate::maux_resolve_clients::run_mrs(c, crate::maux_resolve_clients::MrsMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("maux_resolve_clients_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_mst_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MSTCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_mshwrap_test_t_sigint_contract", seed, budget), mst_gen(), |case: MSTCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "mst_k0".into(), 1 => "mst_k1".into(), 2 => "mst_k2".into(), _ => "mst_k3".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::mshwrap_test_t_sigint::run_mst_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::mshwrap_test_t_sigint::mst_witness_case());
    let modes = crate::mshwrap_test_t_sigint::MST_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::mshwrap_test_t_sigint::run_mst(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::mshwrap_test_t_sigint::run_mst(c, crate::mshwrap_test_t_sigint::MstMut::Clean),
            crate::mshwrap_test_t_sigint::run_mst(c, crate::mshwrap_test_t_sigint::MstMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("mshwrap_test_t_sigint_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_urp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<URPCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_userland_polish_contract", seed, budget), urp_gen(), |case: URPCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "urp_k0".into(), 1 => "urp_k1".into(), 2 => "urp_k2".into(), _ => "urp_k3".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::userland_polish::run_urp_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::userland_polish::urp_witness_case());
    let modes = crate::userland_polish::URP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::userland_polish::run_urp(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::userland_polish::run_urp(c, crate::userland_polish::UrpMut::Clean),
            crate::userland_polish::run_urp(c, crate::userland_polish::UrpMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("userland_polish_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_nic_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<NicCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_process_nice_contract", seed, budget), nic_gen(), |case: NicCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "pnc_k0".into(), 1 => "pnc_k1".into(), 2 => "pnc_k2".into(), _ => "pnc_k3".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::process_nice::run_pnc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::process_nice::pnc_witness_case());
    let modes = crate::process_nice::PNC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::process_nice::run_pnc(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::process_nice::run_pnc(c, crate::process_nice::PncMut::Clean),
            crate::process_nice::run_pnc(c, crate::process_nice::PncMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("process_nice_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_tzn_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<TzCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_timezone_parser_and_consumers_contract", seed, budget), tzn_gen(), |case: TzCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "tzn_k0".into(), 1 => "tzn_k1".into(), 2 => "tzn_k2".into(), 3 => "tzn_k3".into(), 4 => "tzn_k4".into(), _ => "tzn_k5".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::timezone_consumers::run_tzn_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::timezone_consumers::tzn_witness_case());
    let modes = crate::timezone_consumers::TZN_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::timezone_consumers::run_tzn(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::timezone_consumers::run_tzn(c, crate::timezone_consumers::TznMut::Clean),
            crate::timezone_consumers::run_tzn(c, crate::timezone_consumers::TznMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("timezone_parser_and_consumers_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_hsm_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<HsmCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_coproc_offload_hotspot_map_contract", seed, budget), hsm_gen(), |case: HsmCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "hsm_k0".into(), 1 => "hsm_k1".into(), 2 => "hsm_k2".into(), 3 => "hsm_k3".into(), 4 => "hsm_k4".into(), _ => "hsm_k5".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::coproc_hotspot::run_hsm_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::coproc_hotspot::hsm_witness_case());
    let modes = crate::coproc_hotspot::HSM_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::coproc_hotspot::run_hsm(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::coproc_hotspot::run_hsm(c, crate::coproc_hotspot::HsmMut::Clean),
            crate::coproc_hotspot::run_hsm(c, crate::coproc_hotspot::HsmMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("coproc_offload_hotspot_map_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_tsw_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<TsCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_time_cmd_and_offload_switch_contract", seed, budget), tsw_gen(), |case: TsCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "tsw_k0".into(), 1 => "tsw_k1".into(), 2 => "tsw_k2".into(), 3 => "tsw_k3".into(), 4 => "tsw_k4".into(), _ => "tsw_k5".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::time_offload::run_tsw_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::time_offload::tsw_witness_case());
    let modes = crate::time_offload::TSW_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::time_offload::run_tsw(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::time_offload::run_tsw(c, crate::time_offload::TswMut::Clean),
            crate::time_offload::run_tsw(c, crate::time_offload::TswMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("time_cmd_and_offload_switch_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}




fn run_afr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AfrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2fpga_reducer_rtl_contract", seed, budget), afr_gen(), |case: AfrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "afr_k0".into(), 1 => "afr_k1".into(), 2 => "afr_k2".into(), 3 => "afr_k3".into(), 4 => "afr_k4".into(), 5 => "afr_k5".into(), _ => "afr_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2fpga_reducer_rtl::run_afr_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2fpga_reducer_rtl::afr_witness_case());
    let modes = crate::a2fpga_reducer_rtl::AFR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2fpga_reducer_rtl::run_afr(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2fpga_reducer_rtl::run_afr(c, crate::a2fpga_reducer_rtl::AfrMut::Clean),
            crate::a2fpga_reducer_rtl::run_afr(c, crate::a2fpga_reducer_rtl::AfrMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("a2fpga_reducer_rtl_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wbc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WbcCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_bus_snoop_coherence_contract", seed, budget), wbc_gen(), |case: WbcCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wbc_k0".into(), 1 => "wbc_k1".into(), 2 => "wbc_k2".into(), 3 => "wbc_k3".into(), 4 => "wbc_k4".into(), 5 => "wbc_k5".into(), _ => "wbc_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_bus_coherence::run_wbc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_bus_coherence::wbc_witness_case());
    let modes = crate::wpu_bus_coherence::WBC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_bus_coherence::run_wbc(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_bus_coherence::run_wbc(c, crate::wpu_bus_coherence::WbcMut::Clean),
            crate::wpu_bus_coherence::run_wbc(c, crate::wpu_bus_coherence::WbcMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_bus_snoop_coherence_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_bpr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<BprCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_bank1_pty_busy_refusal_contract", seed, budget), bpr_gen(), |case: BprCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "bpr_k0".into(), 1 => "bpr_k1".into(), 2 => "bpr_k2".into(), 3 => "bpr_k3".into(), 4 => "bpr_k4".into(), 5 => "bpr_k5".into(), _ => "bpr_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::bank1_pty_busy::run_bpr_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::bank1_pty_busy::bpr_witness_case());
    let modes = crate::bank1_pty_busy::BPR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::bank1_pty_busy::run_bpr(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::bank1_pty_busy::run_bpr(c, crate::bank1_pty_busy::BprMut::Clean),
            crate::bank1_pty_busy::run_bpr(c, crate::bank1_pty_busy::BprMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("bank1_pty_busy_refusal_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_fcs_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<FcsCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_fpga_crc_seed_streaming_contract", seed, budget), fcs_gen(), |case: FcsCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "fcs_k0".into(), 1 => "fcs_k1".into(), 2 => "fcs_k2".into(), 3 => "fcs_k3".into(), 4 => "fcs_k4".into(), 5 => "fcs_k5".into(), _ => "fcs_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::fpga_crc_seed::run_fcs_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::fpga_crc_seed::fcs_witness_case());
    let modes = crate::fpga_crc_seed::FCS_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::fpga_crc_seed::run_fcs(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::fpga_crc_seed::run_fcs(c, crate::fpga_crc_seed::FcsMut::Clean),
            crate::fpga_crc_seed::run_fcs(c, crate::fpga_crc_seed::FcsMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("fpga_crc_seed_streaming_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wpm_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WpmCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_wpupred_multibank_contract", seed, budget), wpm_gen(), |case: WpmCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wpm_k0".into(), 1 => "wpm_k1".into(), 2 => "wpm_k2".into(), 3 => "wpm_k3".into(), 4 => "wpm_k4".into(), 5 => "wpm_k5".into(), _ => "wpm_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpupred_multibank::run_wpm_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpupred_multibank::wpm_witness_case());
    let modes = crate::wpupred_multibank::WPM_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpupred_multibank::run_wpm(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpupred_multibank::run_wpm(c, crate::wpupred_multibank::WpmMut::Clean),
            crate::wpupred_multibank::run_wpm(c, crate::wpupred_multibank::WpmMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_wpupred_multibank_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_mlr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MlrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_fpga_multilane_reducer_contract", seed, budget), mlr_gen(), |case: MlrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "mlr_k0".into(), 1 => "mlr_k1".into(), 2 => "mlr_k2".into(), 3 => "mlr_k3".into(), 4 => "mlr_k4".into(), 5 => "mlr_k5".into(), _ => "mlr_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::fpga_multilane::run_mlr_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::fpga_multilane::mlr_witness_case());
    let modes = crate::fpga_multilane::MLR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::fpga_multilane::run_mlr(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::fpga_multilane::run_mlr(c, crate::fpga_multilane::MlrMut::Clean),
            crate::fpga_multilane::run_mlr(c, crate::fpga_multilane::MlrMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("fpga_multilane_reducer_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_mwp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MwpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_multiwindow_prefetch_contract", seed, budget), mwp_gen(), |case: MwpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "mwp_k0".into(), 1 => "mwp_k1".into(), 2 => "mwp_k2".into(), 3 => "mwp_k3".into(), 4 => "mwp_k4".into(), 5 => "mwp_k5".into(), _ => "mwp_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::multiwindow_prefetch::run_mwp_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::multiwindow_prefetch::mwp_witness_case());
    let modes = crate::multiwindow_prefetch::MWP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::multiwindow_prefetch::run_mwp(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::multiwindow_prefetch::run_mwp(c, crate::multiwindow_prefetch::MwpMut::Clean),
            crate::multiwindow_prefetch::run_mwp(c, crate::multiwindow_prefetch::MwpMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_multiwindow_prefetch_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_d4f_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<D4fCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_drive4_master_fold_contract", seed, budget), d4f_gen(), |case: D4fCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "d4f_k0".into(), 1 => "d4f_k1".into(), 2 => "d4f_k2".into(), 3 => "d4f_k3".into(), 4 => "d4f_k4".into(), 5 => "d4f_k5".into(), _ => "d4f_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::drive4_fold::run_d4f_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::drive4_fold::d4f_witness_case());
    let modes = crate::drive4_fold::D4F_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::drive4_fold::run_d4f(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::drive4_fold::run_d4f(c, crate::drive4_fold::D4fMut::Clean),
            crate::drive4_fold::run_d4f(c, crate::drive4_fold::D4fMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("drive4_master_fold_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_hfs_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<HfsCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_harness_failfast_and_a2xterm_scorer_contract", seed, budget), hfs_gen(), |case: HfsCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "hfs_k0".into(), 1 => "hfs_k1".into(), 2 => "hfs_k2".into(), 3 => "hfs_k3".into(), 4 => "hfs_k4".into(), 5 => "hfs_k5".into(), _ => "hfs_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::harness_scorer::run_hfs_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::harness_scorer::hfs_witness_case());
    let modes = crate::harness_scorer::HFS_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::harness_scorer::run_hfs(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::harness_scorer::run_hfs(c, crate::harness_scorer::HfsMut::Clean),
            crate::harness_scorer::run_hfs(c, crate::harness_scorer::HfsMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("harness_failfast_and_a2xterm_scorer_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_cwo_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CwoCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_userland_cycle_opt_waves12_contract", seed, budget), cwo_gen(), |case: CwoCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "cwo_k0".into(), 1 => "cwo_k1".into(), 2 => "cwo_k2".into(), 3 => "cwo_k3".into(), 4 => "cwo_k4".into(), 5 => "cwo_k5".into(), _ => "cwo_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cycle_waves::run_cwo_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cycle_waves::cwo_witness_case());
    let modes = crate::cycle_waves::CWO_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cycle_waves::run_cwo(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cycle_waves::run_cwo(c, crate::cycle_waves::CwoMut::Clean),
            crate::cycle_waves::run_cwo(c, crate::cycle_waves::CwoMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("userland_cycle_opt_waves12_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_tw9_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<Tw9Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_tinyfmt_wave9_headroom_contract", seed, budget), tw9_gen(), |case: Tw9Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "tw9_k0".into(), 1 => "tw9_k1".into(), 2 => "tw9_k2".into(), 3 => "tw9_k3".into(), 4 => "tw9_k4".into(), 5 => "tw9_k5".into(), _ => "tw9_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::tinyfmt_wave9::run_tw9_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::tinyfmt_wave9::tw9_witness_case());
    let modes = crate::tinyfmt_wave9::TW9_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::tinyfmt_wave9::run_tw9(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::tinyfmt_wave9::run_tw9(c, crate::tinyfmt_wave9::Tw9Mut::Clean),
            crate::tinyfmt_wave9::run_tw9(c, crate::tinyfmt_wave9::Tw9Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("tinyfmt_wave9_headroom_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_dpc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<DpcCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_direct_pty_console_busy_contract", seed, budget), dpc_gen(), |case: DpcCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "dpc_k0".into(), 1 => "dpc_k1".into(), 2 => "dpc_k2".into(), 3 => "dpc_k3".into(), 4 => "dpc_k4".into(), 5 => "dpc_k5".into(), _ => "dpc_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::direct_pty_console::run_dpc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::direct_pty_console::dpc_witness_case());
    let modes = crate::direct_pty_console::DPC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::direct_pty_console::run_dpc(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::direct_pty_console::run_dpc(c, crate::direct_pty_console::DpcMut::Clean),
            crate::direct_pty_console::run_dpc(c, crate::direct_pty_console::DpcMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("direct_pty_console_busy_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_twn_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<TwnCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_tinyfmt_wave10_headroom_contract", seed, budget), twn_gen(), |case: TwnCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "twn_k0".into(), 1 => "twn_k1".into(), 2 => "twn_k2".into(), 3 => "twn_k3".into(), 4 => "twn_k4".into(), 5 => "twn_k5".into(), _ => "twn_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::tinyfmt_wave10::run_twn_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::tinyfmt_wave10::twn_witness_case());
    let modes = crate::tinyfmt_wave10::TWN_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::tinyfmt_wave10::run_twn(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::tinyfmt_wave10::run_twn(c, crate::tinyfmt_wave10::TwnMut::Clean),
            crate::tinyfmt_wave10::run_twn(c, crate::tinyfmt_wave10::TwnMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("tinyfmt_wave10_headroom_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_cst_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CstCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cycle_opt_service_sysmon_top_contract", seed, budget), cst_gen(), |case: CstCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "cst_k0".into(), 1 => "cst_k1".into(), 2 => "cst_k2".into(), 3 => "cst_k3".into(), 4 => "cst_k4".into(), 5 => "cst_k5".into(), 6 => "cst_k6".into(), _ => "cst_k7".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cycle_service_top::run_cst_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cycle_service_top::cst_witness_case());
    let modes = crate::cycle_service_top::CST_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cycle_service_top::run_cst(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cycle_service_top::run_cst(c, crate::cycle_service_top::CstMut::Clean),
            crate::cycle_service_top::run_cst(c, crate::cycle_service_top::CstMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("cycle_opt_service_sysmon_top_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_elb_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<ElbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cycle_opt_ed_and_lc_bench_contract", seed, budget), elb_gen(), |case: ElbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "elb_k0".into(), 1 => "elb_k1".into(), 2 => "elb_k2".into(), _ => "elb_k3".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::ed_lc_bench::run_elb_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::ed_lc_bench::elb_witness_case());
    let modes = crate::ed_lc_bench::ELB_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::ed_lc_bench::run_elb(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::ed_lc_bench::run_elb(c, crate::ed_lc_bench::ElbMut::Clean),
            crate::ed_lc_bench::run_elb(c, crate::ed_lc_bench::ElbMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("cycle_opt_ed_and_lc_bench_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_pi0_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<Pi0Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_pty_pair0_isolation_contract", seed, budget), pi0_gen(), |case: Pi0Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "pi0_k0".into(), 1 => "pi0_k1".into(), 2 => "pi0_k2".into(), _ => "pi0_k3".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::pty_pair0::run_pi0_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::pty_pair0::pi0_witness_case());
    let modes = crate::pty_pair0::PI0_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::pty_pair0::run_pi0(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::pty_pair0::run_pi0(c, crate::pty_pair0::Pi0Mut::Clean),
            crate::pty_pair0::run_pi0(c, crate::pty_pair0::Pi0Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("pty_pair0_isolation_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_hnw_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<HnwCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_headroom_tinyfmt_net_wave11_contract", seed, budget), hnw_gen(), |case: HnwCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "hnw_k0".into(), 1 => "hnw_k1".into(), 2 => "hnw_k2".into(), 3 => "hnw_k3".into(), 4 => "hnw_k4".into(), 5 => "hnw_k5".into(), 6 => "hnw_k6".into(), 7 => "hnw_k7".into(), 8 => "hnw_k8".into(), 9 => "hnw_k9".into(), 10 => "hnw_k10".into(), _ => "hnw_k11".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::tinyfmt_net_wave11::run_hnw_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::tinyfmt_net_wave11::hnw_witness_case());
    let modes = crate::tinyfmt_net_wave11::HNW_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::tinyfmt_net_wave11::run_hnw(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::tinyfmt_net_wave11::run_hnw(c, crate::tinyfmt_net_wave11::HnwMut::Clean),
            crate::tinyfmt_net_wave11::run_hnw(c, crate::tinyfmt_net_wave11::HnwMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("headroom_tinyfmt_net_wave11_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_gfr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<GfrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_guest_fopen_raw_io_contract", seed, budget), gfr_gen(), |case: GfrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "gfr_k0".into(), 1 => "gfr_k1".into(), 2 => "gfr_k2".into(), 3 => "gfr_k3".into(), 4 => "gfr_k4".into(), 5 => "gfr_k5".into(), 6 => "gfr_k6".into(), 7 => "gfr_k7".into(), 8 => "gfr_k8".into(), _ => "gfr_k9".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::guest_fopen_raw::run_gfr_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::guest_fopen_raw::gfr_witness_case());
    let modes = crate::guest_fopen_raw::GFR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::guest_fopen_raw::run_gfr(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::guest_fopen_raw::run_gfr(c, crate::guest_fopen_raw::GfrMut::Clean),
            crate::guest_fopen_raw::run_gfr(c, crate::guest_fopen_raw::GfrMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("guest_fopen_raw_io_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_w13_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<W13Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_headroom_wave13_tui_sscstat_contract", seed, budget), w13_gen(), |case: W13Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "w13_k0".into(), 1 => "w13_k1".into(), 2 => "w13_k2".into(), 3 => "w13_k3".into(), 4 => "w13_k4".into(), 5 => "w13_k5".into(), 6 => "w13_k6".into(), 7 => "w13_k7".into(), 8 => "w13_k8".into(), 9 => "w13_k9".into(), _ => "w13_k10".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wave13_tui_sscstat::run_w13_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wave13_tui_sscstat::w13_witness_case());
    let modes = crate::wave13_tui_sscstat::W13_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wave13_tui_sscstat::run_w13(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wave13_tui_sscstat::run_w13(c, crate::wave13_tui_sscstat::W13Mut::Clean),
            crate::wave13_tui_sscstat::run_w13(c, crate::wave13_tui_sscstat::W13Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("headroom_wave13_tui_sscstat_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_w14_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<W14Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_headroom_wave14_base64_cp_contract", seed, budget), w14_gen(), |case: W14Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "w14_k0".into(), 1 => "w14_k1".into(), 2 => "w14_k2".into(), 3 => "w14_k3".into(), 4 => "w14_k4".into(), 5 => "w14_k5".into(), 6 => "w14_k6".into(), 7 => "w14_k7".into(), 8 => "w14_k8".into(), 9 => "w14_k9".into(), 10 => "w14_k10".into(), _ => "w14_k11".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wave14_base64cp::run_w14_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wave14_base64cp::w14_witness_case());
    let modes = crate::wave14_base64cp::W14_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wave14_base64cp::run_w14(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wave14_base64cp::run_w14(c, crate::wave14_base64cp::W14Mut::Clean),
            crate::wave14_base64cp::run_w14(c, crate::wave14_base64cp::W14Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("headroom_wave14_base64_cp_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_w15_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<W15Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_headroom_wave15_jq_cron_w5100_contract", seed, budget), w15_gen(), |case: W15Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "w15_k0".into(), 1 => "w15_k1".into(), 2 => "w15_k2".into(), 3 => "w15_k3".into(), 4 => "w15_k4".into(), 5 => "w15_k5".into(), 6 => "w15_k6".into(), 7 => "w15_k7".into(), 8 => "w15_k8".into(), 9 => "w15_k9".into(), 10 => "w15_k10".into(), _ => "w15_k11".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wave15_jq_cron::run_w15_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wave15_jq_cron::w15_witness_case());
    let modes = crate::wave15_jq_cron::W15_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wave15_jq_cron::run_w15(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wave15_jq_cron::run_w15(c, crate::wave15_jq_cron::W15Mut::Clean),
            crate::wave15_jq_cron::run_w15(c, crate::wave15_jq_cron::W15Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("headroom_wave15_jq_cron_w5100_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_w16_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<W16Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_headroom_wave16_cogs_spflash_blkbench_contract", seed, budget), w16_gen(), |case: W16Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "w16_k0".into(), 1 => "w16_k1".into(), 2 => "w16_k2".into(), 3 => "w16_k3".into(), 4 => "w16_k4".into(), 5 => "w16_k5".into(), 6 => "w16_k6".into(), 7 => "w16_k7".into(), 8 => "w16_k8".into(), 9 => "w16_k9".into(), _ => "w16_k10".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wave16_cogs_spflash::run_w16_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wave16_cogs_spflash::w16_witness_case());
    let modes = crate::wave16_cogs_spflash::W16_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wave16_cogs_spflash::run_w16(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wave16_cogs_spflash::run_w16(c, crate::wave16_cogs_spflash::W16Mut::Clean),
            crate::wave16_cogs_spflash::run_w16(c, crate::wave16_cogs_spflash::W16Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("headroom_wave16_cogs_spflash_blkbench_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_mpe_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MpeCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_msh_prefix_env_export_contract", seed, budget), mpe_gen(), |case: MpeCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "mpe_k0".into(), 1 => "mpe_k1".into(), 2 => "mpe_k2".into(), _ => "mpe_k3".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::msh_prefix_env::run_mpe_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::msh_prefix_env::mpe_witness_case());
    let modes = crate::msh_prefix_env::MPE_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::msh_prefix_env::run_mpe(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::msh_prefix_env::run_mpe(c, crate::msh_prefix_env::MpeMut::Clean),
            crate::msh_prefix_env::run_mpe(c, crate::msh_prefix_env::MpeMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("msh_prefix_env_export_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_w17_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<W17Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_headroom_wave17_oz_recipe_sweep_contract", seed, budget), w17_gen(), |case: W17Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "w17_k0".into(), 1 => "w17_k1".into(), 2 => "w17_k2".into(), _ => "w17_k3".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wave17_oz_sweep::run_w17_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wave17_oz_sweep::w17_witness_case());
    let modes = crate::wave17_oz_sweep::W17_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wave17_oz_sweep::run_w17(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wave17_oz_sweep::run_w17(c, crate::wave17_oz_sweep::W17Mut::Clean),
            crate::wave17_oz_sweep::run_w17(c, crate::wave17_oz_sweep::W17Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("headroom_wave17_oz_recipe_sweep_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_bs4_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<Bs4Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_msh_bigscript_4k_buffer_contract", seed, budget), bs4_gen(), |case: Bs4Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "bs4_k0".into(), 1 => "bs4_k1".into(), 2 => "bs4_k2".into(), 3 => "bs4_k3".into(), 4 => "bs4_k4".into(), _ => "bs4_k5".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::msh_bigscript::run_bs4_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::msh_bigscript::bs4_witness_case());
    let modes = crate::msh_bigscript::BS4_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::msh_bigscript::run_bs4(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::msh_bigscript::run_bs4(c, crate::msh_bigscript::Bs4Mut::Clean),
            crate::msh_bigscript::run_bs4(c, crate::msh_bigscript::Bs4Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("msh_bigscript_4k_buffer_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_muh_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MuhCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_msh_unified_headroom_prefix_contract", seed, budget), muh_gen(), |case: MuhCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "muh_k0".into(), 1 => "muh_k1".into(), 2 => "muh_k2".into(), 3 => "muh_k3".into(), 4 => "muh_k4".into(), _ => "muh_k5".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::msh_unified::run_muh_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::msh_unified::muh_witness_case());
    let modes = crate::msh_unified::MUH_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::msh_unified::run_muh(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::msh_unified::run_muh(c, crate::msh_unified::MuhMut::Clean),
            crate::msh_unified::run_muh(c, crate::msh_unified::MuhMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("msh_unified_headroom_prefix_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_stc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<StcCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_stream_tools_cmp_strings_comm_cycle_contract", seed, budget), stc_gen(), |case: StcCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "stc_k0".into(), 1 => "stc_k1".into(), 2 => "stc_k2".into(), 3 => "stc_k3".into(), _ => "stc_k4".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::stream_tools::run_stc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::stream_tools::stc_witness_case());
    let modes = crate::stream_tools::STC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::stream_tools::run_stc(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::stream_tools::run_stc(c, crate::stream_tools::StcMut::Clean),
            crate::stream_tools::run_stc(c, crate::stream_tools::StcMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("stream_tools_cmp_strings_comm_cycle_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_shg_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<ShgCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_service_heap_guard_and_reclaim_contract", seed, budget), shg_gen(), |case: ShgCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("shg_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::service_heap::run_shg_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::service_heap::shg_witness_case());
    let modes = crate::service_heap::SHG_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::service_heap::run_shg(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::service_heap::run_shg(c, crate::service_heap::ShgMut::Clean),
            crate::service_heap::run_shg(c, crate::service_heap::ShgMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("service_heap_guard_and_reclaim_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_nst_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<NstCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_native_sbase_text_tools_cycle_contract", seed, budget), nst_gen(), |case: NstCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("nst_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::native_text_tools::run_nst_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::native_text_tools::nst_witness_case());
    let modes = crate::native_text_tools::NST_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::native_text_tools::run_nst(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::native_text_tools::run_nst(c, crate::native_text_tools::NstMut::Clean),
            crate::native_text_tools::run_nst(c, crate::native_text_tools::NstMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("native_sbase_text_tools_cycle_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_jqr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<JqrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_jq_raw_io_no_stdio_contract", seed, budget), jqr_gen(), |case: JqrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("jqr_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::jq_raw_io::run_jqr_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::jq_raw_io::jqr_witness_case());
    let modes = crate::jq_raw_io::JQR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::jq_raw_io::run_jqr(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::jq_raw_io::run_jqr(c, crate::jq_raw_io::JqrMut::Clean),
            crate::jq_raw_io::run_jqr(c, crate::jq_raw_io::JqrMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("jq_raw_io_no_stdio_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_fd3_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<Fd3Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_maux_fd3_text_decode_contract", seed, budget), fd3_gen(), |case: Fd3Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("fd3_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::maux_fd3_decode::run_fd3_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::maux_fd3_decode::fd3_witness_case());
    let modes = crate::maux_fd3_decode::FD3_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::maux_fd3_decode::run_fd3(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::maux_fd3_decode::run_fd3(c, crate::maux_fd3_decode::Fd3Mut::Clean),
            crate::maux_fd3_decode::run_fd3(c, crate::maux_fd3_decode::Fd3Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("maux_fd3_text_decode_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_kd6_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<Kd6Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_kernel_headroom_patch0056_deadcode_contract", seed, budget), kd6_gen(), |case: Kd6Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("kd6_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::kernel_headroom::run_kd6_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::kernel_headroom::kd6_witness_case());
    let modes = crate::kernel_headroom::KD6_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::kernel_headroom::run_kd6(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::kernel_headroom::run_kd6(c, crate::kernel_headroom::Kd6Mut::Clean),
            crate::kernel_headroom::run_kd6(c, crate::kernel_headroom::Kd6Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("kernel_headroom_patch0056_deadcode_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}



fn run_hzc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<HzcCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_hostname_woz0_and_uname_contract", seed, budget), hzc_gen(), |case: HzcCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("hzc_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::hostname_woz0::run_hzc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::hostname_woz0::hzc_witness_case());
    let modes = crate::hostname_woz0::HZC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::hostname_woz0::run_hzc(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::hostname_woz0::run_hzc(c, crate::hostname_woz0::HzcMut::Clean),
            crate::hostname_woz0::run_hzc(c, crate::hostname_woz0::HzcMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("hostname_woz0_and_uname_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}



fn run_psc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PscCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_woz0_ps1_profile_contract", seed, budget), psc_gen(), |case: PscCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("psc_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::woz0_ps1_profile::run_psc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::woz0_ps1_profile::psc_witness_case());
    let modes = crate::woz0_ps1_profile::PSC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::woz0_ps1_profile::run_psc(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::woz0_ps1_profile::run_psc(c, crate::woz0_ps1_profile::PscMut::Clean),
            crate::woz0_ps1_profile::run_psc(c, crate::woz0_ps1_profile::PscMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("woz0_ps1_profile_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}



fn run_wsa_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WsaCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_slot_addr_abi_contract", seed, budget), wsa_gen(), |case: WsaCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("wsa_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_slot_addr_abi::run_wsa_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_slot_addr_abi::wsa_witness_case());
    let modes = crate::wpu_slot_addr_abi::WSA_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_slot_addr_abi::run_wsa(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_slot_addr_abi::run_wsa(c, crate::wpu_slot_addr_abi::WsaMut::Clean),
            crate::wpu_slot_addr_abi::run_wsa(c, crate::wpu_slot_addr_abi::WsaMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_slot_addr_abi_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}



fn run_wob_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WobCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_output_ceiling_boundary_isolation_contract", seed, budget), wob_gen(), |case: WobCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("wob_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_output_ceiling_boundary::run_wob_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_output_ceiling_boundary::wob_witness_case());
    let modes = crate::wpu_output_ceiling_boundary::WOB_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_output_ceiling_boundary::run_wob(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_output_ceiling_boundary::run_wob(c, crate::wpu_output_ceiling_boundary::WobMut::Clean),
            crate::wpu_output_ceiling_boundary::run_wob(c, crate::wpu_output_ceiling_boundary::WobMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_output_ceiling_boundary_isolation_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}



fn run_fop_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<FopCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_fpga_observability_polarity_contract", seed, budget), fop_gen(), |case: FopCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("fop_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::fpga_observability_polarity::run_fop_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::fpga_observability_polarity::fop_witness_case());
    let modes = crate::fpga_observability_polarity::FOP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::fpga_observability_polarity::run_fop(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::fpga_observability_polarity::run_fop(c, crate::fpga_observability_polarity::FopMut::Clean),
            crate::fpga_observability_polarity::run_fop(c, crate::fpga_observability_polarity::FopMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("fpga_observability_polarity_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}



fn run_lmc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<LmcCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_ls_multicol_fast_stat_contract", seed, budget), lmc_gen(), |case: LmcCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("lmc_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::ls_multicol_fast_stat::run_lmc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::ls_multicol_fast_stat::lmc_witness_case());
    let modes = crate::ls_multicol_fast_stat::LMC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::ls_multicol_fast_stat::run_lmc(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::ls_multicol_fast_stat::run_lmc(c, crate::ls_multicol_fast_stat::LmcMut::Clean),
            crate::ls_multicol_fast_stat::run_lmc(c, crate::ls_multicol_fast_stat::LmcMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("ls_multicol_fast_stat_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}



fn run_mpa_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MpaCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_msh_prefix_env_assignment_contract", seed, budget), mpa_gen(), |case: MpaCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("mpa_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::msh_prefix_env_assignment::run_mpa_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::msh_prefix_env_assignment::mpa_witness_case());
    let modes = crate::msh_prefix_env_assignment::MPA_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::msh_prefix_env_assignment::run_mpa(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::msh_prefix_env_assignment::run_mpa(c, crate::msh_prefix_env_assignment::MpaMut::Clean),
            crate::msh_prefix_env_assignment::run_mpa(c, crate::msh_prefix_env_assignment::MpaMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("msh_prefix_env_assignment_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}



fn run_cdc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CdcCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_cdc_frame_link_contract", seed, budget), cdc_gen(), |case: CdcCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("cdc_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_cdc_frame_link::run_cdc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_cdc_frame_link::cdc_witness_case());
    let modes = crate::wpu_cdc_frame_link::CDC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_cdc_frame_link::run_cdc(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_cdc_frame_link::run_cdc(c, crate::wpu_cdc_frame_link::CdcMut::Clean),
            crate::wpu_cdc_frame_link::run_cdc(c, crate::wpu_cdc_frame_link::CdcMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_cdc_frame_link_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_pes_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PesCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_predictor_prime_eval_split_contract", seed, budget), pes_gen(), |case: PesCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("pes_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::predictor_prime_eval_split::run_pes_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::predictor_prime_eval_split::pes_witness_case());
    let modes = crate::predictor_prime_eval_split::PES_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::predictor_prime_eval_split::run_pes(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::predictor_prime_eval_split::run_pes(c, crate::predictor_prime_eval_split::PesMut::Clean),
            crate::predictor_prime_eval_split::run_pes(c, crate::predictor_prime_eval_split::PesMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("predictor_prime_eval_split_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_dbr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<DbrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_dirent_boundary_roundtrip", seed, budget), dbr_gen(), |case: DbrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("dbr_k{}", inp.kind));
                a.coverage.insert(format!("dbr_n{}", len_bucket(inp.n as u64)));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::dirent_boundary_roundtrip::run_dbr_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::dirent_boundary_roundtrip::dbr_witness_case());
    let modes = crate::dirent_boundary_roundtrip::DBR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::dirent_boundary_roundtrip::run_dbr(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::dirent_boundary_roundtrip::run_dbr(c, crate::dirent_boundary_roundtrip::DbrMut::Clean),
            crate::dirent_boundary_roundtrip::run_dbr(c, crate::dirent_boundary_roundtrip::DbrMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("dirent_boundary_roundtrip", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_mes_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<MesCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_msh_edfix_staging_safety", seed, budget), mes_gen(), |case: MesCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("mes_k{}", inp.kind));
                a.coverage.insert(format!("mes_a{}", len_bucket(inp.a as u64)));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::msh_edfix_staging_safety::run_mes_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::msh_edfix_staging_safety::mes_witness_case());
    let modes = crate::msh_edfix_staging_safety::MES_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::msh_edfix_staging_safety::run_mes(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::msh_edfix_staging_safety::run_mes(c, crate::msh_edfix_staging_safety::MesMut::Clean),
            crate::msh_edfix_staging_safety::run_mes(c, crate::msh_edfix_staging_safety::MesMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("msh_edfix_staging_safety", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_fcp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<FcpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_find_cmd_path_bound", seed, budget), fcp_gen(), |case: FcpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("fcp_k{}", inp.kind));
                a.coverage.insert(format!("fcp_a{}", len_bucket(inp.a as u64)));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::find_cmd_path_bound::run_fcp_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::find_cmd_path_bound::fcp_witness_case());
    let modes = crate::find_cmd_path_bound::FCP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::find_cmd_path_bound::run_fcp(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::find_cmd_path_bound::run_fcp(c, crate::find_cmd_path_bound::FcpMut::Clean),
            crate::find_cmd_path_bound::run_fcp(c, crate::find_cmd_path_bound::FcpMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("find_cmd_path_bound", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_mcp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<McpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_msh_cmd_pos_reserved", seed, budget), mcp_gen(), |case: McpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("mcp_k{}", inp.kind));
                a.coverage.insert(format!("mcp_a{}", len_bucket(inp.a as u64)));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::msh_cmd_pos_reserved::run_mcp_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::msh_cmd_pos_reserved::mcp_witness_case());
    let modes = crate::msh_cmd_pos_reserved::MCP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::msh_cmd_pos_reserved::run_mcp(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::msh_cmd_pos_reserved::run_mcp(c, crate::msh_cmd_pos_reserved::McpMut::Clean),
            crate::msh_cmd_pos_reserved::run_mcp(c, crate::msh_cmd_pos_reserved::McpMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("msh_cmd_pos_reserved", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_dds_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<DdsCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_direct_drv_stride", seed, budget), dds_gen(), |case: DdsCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("dds_k{}", inp.kind));
                a.coverage.insert(format!("dds_a{}", len_bucket(inp.a as u64)));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::direct_drv_stride::run_dds_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::direct_drv_stride::dds_witness_case());
    let modes = crate::direct_drv_stride::DDS_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::direct_drv_stride::run_dds(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::direct_drv_stride::run_dds(c, crate::direct_drv_stride::DdsMut::Clean),
            crate::direct_drv_stride::run_dds(c, crate::direct_drv_stride::DdsMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("direct_drv_stride", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_tnv_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<TnvCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_timeout_nap_and_vfs_mode", seed, budget), tnv_gen(), |case: TnvCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("tnv_k{}", inp.kind));
                a.coverage.insert(format!("tnv_a{}", len_bucket(inp.a as u64)));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::timeout_nap_and_vfs_mode::run_tnv_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::timeout_nap_and_vfs_mode::tnv_witness_case());
    let modes = crate::timeout_nap_and_vfs_mode::TNV_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::timeout_nap_and_vfs_mode::run_tnv(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::timeout_nap_and_vfs_mode::run_tnv(c, crate::timeout_nap_and_vfs_mode::TnvMut::Clean),
            crate::timeout_nap_and_vfs_mode::run_tnv(c, crate::timeout_nap_and_vfs_mode::TnvMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("timeout_nap_and_vfs_mode", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_fwd_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<FwdCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_find_wide_dirent_readdirw", seed, budget), fwd_gen(), |case: FwdCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("fwd_k{}", inp.kind));
                a.coverage.insert(format!("fwd_a{}", len_bucket(inp.a as u64)));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::find_wide_dirent_readdirw::run_fwd_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::find_wide_dirent_readdirw::fwd_witness_case());
    let modes = crate::find_wide_dirent_readdirw::FWD_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::find_wide_dirent_readdirw::run_fwd(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::find_wide_dirent_readdirw::run_fwd(c, crate::find_wide_dirent_readdirw::FwdMut::Clean),
            crate::find_wide_dirent_readdirw::run_fwd(c, crate::find_wide_dirent_readdirw::FwdMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("find_wide_dirent_readdirw", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_mcb_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<McbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_msh_cmd_pos_word_boundary", seed, budget), mcb_gen(), |case: McbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("mcb_k{}", inp.kind));
                a.coverage.insert(format!("mcb_a{}", len_bucket(inp.a as u64)));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::msh_cmd_pos_word_boundary::run_mcb_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::msh_cmd_pos_word_boundary::mcb_witness_case());
    let modes = crate::msh_cmd_pos_word_boundary::MCB_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::msh_cmd_pos_word_boundary::run_mcb(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::msh_cmd_pos_word_boundary::run_mcb(c, crate::msh_cmd_pos_word_boundary::McbMut::Clean),
            crate::msh_cmd_pos_word_boundary::run_mcb(c, crate::msh_cmd_pos_word_boundary::McbMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("msh_cmd_pos_word_boundary", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_dmp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<DmpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_dirty_mem_process_contract", seed, budget), dmp_gen(), |case: DmpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("dmp_k{}", inp.kind));
                a.coverage.insert(format!("dmp_f{:02X}", inp.fill));
                a.coverage.insert(format!("dmp_m{:02X}", inp.marker));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::dirty_mem_process_contract::run_dmp_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::dirty_mem_process_contract::dmp_witness_case());
    let modes = crate::dirty_mem_process_contract::DMP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::dirty_mem_process_contract::run_dmp(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::dirty_mem_process_contract::run_dmp(c, crate::dirty_mem_process_contract::DmpMut::Clean),
            crate::dirty_mem_process_contract::run_dmp(c, crate::dirty_mem_process_contract::DmpMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("dirty_mem_process_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_lxr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<LxrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_lsx_recursive_slice_contract", seed, budget), lxr_gen(), |case: LxrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("lxr_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::lsx_recursive_slice::run_lxr_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::lsx_recursive_slice::lxr_witness_case());
    let modes = crate::lsx_recursive_slice::LXR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::lsx_recursive_slice::run_lxr(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::lsx_recursive_slice::run_lxr(c, crate::lsx_recursive_slice::LxrMut::Clean),
            crate::lsx_recursive_slice::run_lxr(c, crate::lsx_recursive_slice::LxrMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("lsx_recursive_slice_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_pmr_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PmrCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_predictor_masked_replay_contract", seed, budget), pmr_gen(), |case: PmrCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("pmr_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::predictor_masked_replay::run_pmr_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::predictor_masked_replay::pmr_witness_case());
    let modes = crate::predictor_masked_replay::PMR_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::predictor_masked_replay::run_pmr(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::predictor_masked_replay::run_pmr(c, crate::predictor_masked_replay::PmrMut::Clean),
            crate::predictor_masked_replay::run_pmr(c, crate::predictor_masked_replay::PmrMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("predictor_masked_replay_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_csf_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<CsfCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_sha256_frame_cap_contract", seed, budget), csf_gen(), |case: CsfCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("csf_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_sha256_frame_cap::run_csf_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_sha256_frame_cap::csf_witness_case());
    let modes = crate::cogs_sha256_frame_cap::CSF_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_sha256_frame_cap::run_csf(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_sha256_frame_cap::run_csf(c, crate::cogs_sha256_frame_cap::CsfMut::Clean),
            crate::cogs_sha256_frame_cap::run_csf(c, crate::cogs_sha256_frame_cap::CsfMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("cogs_sha256_frame_cap_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_abm_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AbmCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_ab_scorer_manifest_contract", seed, budget), abm_gen(), |case: AbmCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("abm_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_ab_scorer_manifest::run_abm_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_ab_scorer_manifest::abm_witness_case());
    let modes = crate::cogs_ab_scorer_manifest::ABM_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_ab_scorer_manifest::run_abm(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_ab_scorer_manifest::run_abm(c, crate::cogs_ab_scorer_manifest::AbmMut::Clean),
            crate::cogs_ab_scorer_manifest::run_abm(c, crate::cogs_ab_scorer_manifest::AbmMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("cogs_ab_scorer_manifest_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_frp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<FrpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_fpga_rw_polarity_observability_contract", seed, budget), frp_gen(), |case: FrpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("frp_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::fpga_rw_polarity_observability::run_frp_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::fpga_rw_polarity_observability::frp_witness_case());
    let modes = crate::fpga_rw_polarity_observability::FRP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::fpga_rw_polarity_observability::run_frp(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::fpga_rw_polarity_observability::run_frp(c, crate::fpga_rw_polarity_observability::FrpMut::Clean),
            crate::fpga_rw_polarity_observability::run_frp(c, crate::fpga_rw_polarity_observability::FrpMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("fpga_rw_polarity_observability_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_woc_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WocCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_output_ceiling_isolation_contract", seed, budget), woc_gen(), |case: WocCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("woc_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_output_ceiling_isolation::run_woc_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_output_ceiling_isolation::woc_witness_case());
    let modes = crate::wpu_output_ceiling_isolation::WOC_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_output_ceiling_isolation::run_woc(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_output_ceiling_isolation::run_woc(c, crate::wpu_output_ceiling_isolation::WocMut::Clean),
            crate::wpu_output_ceiling_isolation::run_woc(c, crate::wpu_output_ceiling_isolation::WocMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_output_ceiling_isolation_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_tfp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<TfpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_tar_fsck_pkill_cycle_opt_contract", seed, budget), tfp_gen(), |case: TfpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("tfp_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::tar_fsck_pkill_cycle_opt::run_tfp_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::tar_fsck_pkill_cycle_opt::tfp_witness_case());
    let modes = crate::tar_fsck_pkill_cycle_opt::TFP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::tar_fsck_pkill_cycle_opt::run_tfp(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::tar_fsck_pkill_cycle_opt::run_tfp(c, crate::tar_fsck_pkill_cycle_opt::TfpMut::Clean),
            crate::tar_fsck_pkill_cycle_opt::run_tfp(c, crate::tar_fsck_pkill_cycle_opt::TfpMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("tar_fsck_pkill_cycle_opt_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_awg_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AwgCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_awk_stack_guard_and_text_decode_contract", seed, budget), awg_gen(), |case: AwgCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(format!("awg_k{}", inp.kind));
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::awk_stack_guard::run_awg_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::awk_stack_guard::awg_witness_case());
    let modes = crate::awk_stack_guard::AWG_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::awk_stack_guard::run_awg(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::awk_stack_guard::run_awg(c, crate::awk_stack_guard::AwgMut::Clean),
            crate::awk_stack_guard::run_awg(c, crate::awk_stack_guard::AwgMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("awk_stack_guard_and_text_decode_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_wsu_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WsuCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_shake_uov_contract", seed, budget), wsu_gen(), |case: WsuCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wsu_k0".into(), 1 => "wsu_k1".into(), 2 => "wsu_k2".into(), 3 => "wsu_k3".into(), 4 => "wsu_k4".into(), 5 => "wsu_k5".into(), 6 => "wsu_k6".into(), _ => "wsu_k7".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_shake_uov::run_wsu_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_shake_uov::wsu_witness_case());
    let modes = crate::wpu_shake_uov::WSU_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_shake_uov::run_wsu(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_shake_uov::run_wsu(c, crate::wpu_shake_uov::WsuMut::Clean),
            crate::wpu_shake_uov::run_wsu(c, crate::wpu_shake_uov::WsuMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_shake_uov_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_wsv_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<WsvCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_mmio_and_svc_offload_contract", seed, budget), wsv_gen(), |case: WsvCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "wsv_k0".into(), 1 => "wsv_k1".into(), 2 => "wsv_k2".into(), 3 => "wsv_k3".into(), 4 => "wsv_k4".into(), 5 => "wsv_k5".into(), _ => "wsv_k6".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_services::run_wsv_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_services::wsv_witness_case());
    let modes = crate::wpu_services::WSV_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_services::run_wsv(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_services::run_wsv(c, crate::wpu_services::WsvMut::Clean),
            crate::wpu_services::run_wsv(c, crate::wpu_services::WsvMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_mmio_and_svc_offload_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_uv_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<UvCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_pqc_uov_verify_contract", seed, budget), uv_gen(), |case: UvCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "uov_k0".into(), 1 => "uov_k1".into(), _ => "uov_k2".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::uov_verify_client::run_uv_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::uov_verify_client::uv_witness_case());
    let modes = crate::uov_verify_client::UV_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::uov_verify_client::run_uv(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::uov_verify_client::run_uv(c, crate::uov_verify_client::UvMut::Clean),
            crate::uov_verify_client::run_uv(c, crate::uov_verify_client::UvMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_pqc_uov_verify_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_e2e_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<E2eCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_wpu_e2e_predictive_offload_contract", seed, budget), e2e_gen(), |case: E2eCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "e2e_k0".into(), 1 => "e2e_k1".into(), 2 => "e2e_k2".into(), 3 => "e2e_k3".into(), 4 => "e2e_k4".into(), _ => "e2e_k5".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::wpu_e2e_bridge::run_e2e_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::wpu_e2e_bridge::e2e_witness_case());
    let modes = crate::wpu_e2e_bridge::E2E_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::wpu_e2e_bridge::run_e2e(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::wpu_e2e_bridge::run_e2e(c, crate::wpu_e2e_bridge::E2eMut::Clean),
            crate::wpu_e2e_bridge::run_e2e(c, crate::wpu_e2e_bridge::E2eMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("wpu_e2e_predictive_offload_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_am5_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<Am5Case>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2mux_phase5_lc_reload_and_margin_contract", seed, budget), am5_gen(), |case: Am5Case| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "am5_reload".into(), 1 => "am5_margin".into(), 2 => "am5_help".into(), _ => "am5_guest".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2mux_phase5_lc_reload_and_margin::run_am5_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2mux_phase5_lc_reload_and_margin::am5_witness_case());
    let modes = crate::a2mux_phase5_lc_reload_and_margin::AM5_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2mux_phase5_lc_reload_and_margin::run_am5(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2mux_phase5_lc_reload_and_margin::run_am5(c, crate::a2mux_phase5_lc_reload_and_margin::Am5Mut::Clean),
            crate::a2mux_phase5_lc_reload_and_margin::run_am5(c, crate::a2mux_phase5_lc_reload_and_margin::Am5Mut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("a2mux_phase5_lc_reload_and_margin_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_amx_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<AmxCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_a2mux_core_state_contract", seed, budget), amx_gen(), |case: AmxCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "amx_core_sequence".into(), 1 => "amx_main_proof".into(), _ => "amx_core_proof".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::a2mux_core_state::run_amx_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::a2mux_core_state::amx_witness_case());
    let modes = crate::a2mux_core_state::AMX_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::a2mux_core_state::run_amx(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::a2mux_core_state::run_amx(c, crate::a2mux_core_state::AmxMut::Clean),
            crate::a2mux_core_state::run_amx(c, crate::a2mux_core_state::AmxMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("a2mux_core_state_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_pt_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PtCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_pty_a2xterm_poll", seed, budget), pt_gen(), |case: PtCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "net_poll_fd".into(),
                    1 => "loop_head".into(),
                    2 => "loop_exit".into(),
                    _ => "pty_pipe".into(),
                });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::pty_a2xterm_poll::run_pt(&case, crate::pty_a2xterm_poll::PtMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::pty_a2xterm_poll::pt_witness_case());
    let modes = crate::pty_a2xterm_poll::PT_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::pty_a2xterm_poll::run_pt(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::pty_a2xterm_poll::run_pt(c, crate::pty_a2xterm_poll::PtMut::Clean),
            crate::pty_a2xterm_poll::run_pt(c, crate::pty_a2xterm_poll::PtMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("pty_a2xterm_poll", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_hp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<HpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_cogs_hash_pkg_manifest", seed, budget), hp_gen(), |case: HpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "hash_once".into(),
                    1 => "hash_build".into(),
                    2 => "pkg_manifest".into(),
                    _ => "emu_gate".into(),
                });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::cogs_hash_pkg_manifest::run_hp(&case, crate::cogs_hash_pkg_manifest::HpMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::cogs_hash_pkg_manifest::hp_witness_case());
    let modes = crate::cogs_hash_pkg_manifest::HP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::cogs_hash_pkg_manifest::run_hp(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::cogs_hash_pkg_manifest::run_hp(c, crate::cogs_hash_pkg_manifest::HpMut::Clean),
            crate::cogs_hash_pkg_manifest::run_hp(c, crate::cogs_hash_pkg_manifest::HpMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("cogs_hash_pkg_manifest", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_ls_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<LsCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_ls_shellsort_readdir", seed, budget), ls_gen(), |case: LsCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind {
                    0 => "shellsort".into(),
                    _ => "readdir".into(),
                });
                if inp.kind == 0 {
                    match inp.p4 {
                        0 => { a.coverage.insert("plain".into()); }
                        1 => { a.coverage.insert("reverse".into()); }
                        2 => { a.coverage.insert("time".into()); }
                        _ => { a.coverage.insert("time_reverse".into()); }
                    }
                }
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::ls_shellsort_readdir::run_ls(&case, crate::ls_shellsort_readdir::LsMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::ls_shellsort_readdir::ls_witness_case());
    let modes = crate::ls_shellsort_readdir::LS_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::ls_shellsort_readdir::run_ls(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::ls_shellsort_readdir::run_ls(c, crate::ls_shellsort_readdir::LsMut::Clean),
            crate::ls_shellsort_readdir::run_ls(c, crate::ls_shellsort_readdir::LsMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("ls_shellsort_readdir", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_rcp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<RcpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_rc_conf_parse", seed, budget), rcp_gen(), |case: RcpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            if case.inputs.iter().any(|i| i.kind == 0) { a.coverage.insert("parse".into()); }
            if case.inputs.iter().any(|i| i.kind == 1) { a.coverage.insert("boot_runlevel".into()); }
            if case.inputs.iter().any(|i| i.kind == 2) { a.coverage.insert("getty_boot".into()); }
            if case.inputs.iter().any(|i| i.kind == 3) { a.coverage.insert("service_lookup".into()); }
            if case.inputs.iter().any(|i| i.kind == 4) { a.coverage.insert("set_enable".into()); }
            if case.inputs.iter().any(|i| i.kind == 5) { a.coverage.insert("parse_pid".into()); }
            if case.inputs.iter().any(|i| i.kind == 6) { a.coverage.insert("name_ok".into()); }
            if case.inputs.iter().any(|i| i.kind == 7) { a.coverage.insert("random_parse".into()); }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 5) { a.coverage.insert("getty_auto".into()); }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 6) { a.coverage.insert("inetd_auto".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::rc_conf_parse::run_rcp(&case, crate::rc_conf_parse::RcpMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::rc_conf_parse::rcp_witness_case());
    let modes = crate::rc_conf_parse::RCP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::rc_conf_parse::run_rcp(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::rc_conf_parse::run_rcp(c, crate::rc_conf_parse::RcpMut::Clean),
            crate::rc_conf_parse::run_rcp(c, crate::rc_conf_parse::RcpMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("rc_conf_parse", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_hcp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<HcpCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_httpd_core_parse", seed, budget), hcp_gen(), |case: HcpCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut parses = 0u64;
            let mut routes = 0u64;
            let mut frames = 0u64;
            let mut puts = 0u64;
            let mut pages = 0u64;
            for op in &case.ops {
                match op {
                    HcpOp::Parse { .. } => parses += 1,
                    HcpOp::Route { .. } | HcpOp::Ci { .. } => routes += 1,
                    HcpOp::Head { .. } | HcpOp::Error { .. } => frames += 1,
                    HcpOp::Put { .. } => puts += 1,
                    HcpOp::Page { .. } => pages += 1,
                }
            }
            a.coverage.insert(format!("parses_{}", len_bucket(parses)));
            a.coverage.insert(format!("routes_{}", len_bucket(routes)));
            a.coverage.insert(format!("ops_{}", len_bucket(case.ops.len() as u64)));
            if frames > 0 {
                a.coverage.insert("frames".into());
            }
            if puts > 0 {
                a.coverage.insert("puts".into());
            }
            if pages > 0 {
                a.coverage.insert("pages".into());
            }
            if case.ops.iter().any(|op| matches!(op, HcpOp::Page { which: 0, .. })) {
                a.coverage.insert("metrics".into());
            }
            if case.ops.iter().any(|op| matches!(op, HcpOp::Page { which: 1, .. })) {
                a.coverage.insert("index".into());
            }
            match crate::httpd_core_parse::run_hcp(&case, crate::httpd_core_parse::HcpMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: the six-byte DELETE
    // method is 405 as shipped, 400 once the method cap stops at five.
    stored.insert(
        0,
        HcpCase::new(vec![HcpOp::Parse { text: b"DELETE / HTTP/1.0\n".to_vec() }]),
    );
    let modes = [
        crate::httpd_core_parse::HcpMut::MethodCap,
        crate::httpd_core_parse::HcpMut::PathCap,
        crate::httpd_core_parse::HcpMut::QueryKeep,
        crate::httpd_core_parse::HcpMut::VersionNoDot,
        crate::httpd_core_parse::HcpMut::VersionPrefix,
        crate::httpd_core_parse::HcpMut::MethodCase,
        crate::httpd_core_parse::HcpMut::CLBound,
        crate::httpd_core_parse::HcpMut::CLLen,
        crate::httpd_core_parse::HcpMut::FormEq,
        crate::httpd_core_parse::HcpMut::BodyOff,
        crate::httpd_core_parse::HcpMut::ReasonForbid,
        crate::httpd_core_parse::HcpMut::ReasonUnknown,
        crate::httpd_core_parse::HcpMut::HeadProto,
        crate::httpd_core_parse::HcpMut::TypeDefault,
        crate::httpd_core_parse::HcpMut::PutuTen,
        crate::httpd_core_parse::HcpMut::PutuPush,
        crate::httpd_core_parse::HcpMut::RouteDot,
        crate::httpd_core_parse::HcpMut::RouteRoot,
        crate::httpd_core_parse::HcpMut::IndexUnit,
        crate::httpd_core_parse::HcpMut::TmpfsUnit,
        crate::httpd_core_parse::HcpMut::WozixError,
        crate::httpd_core_parse::HcpMut::MetricsTick,
        crate::httpd_core_parse::HcpMut::CiBound,
        crate::httpd_core_parse::HcpMut::PathLead,
        crate::httpd_core_parse::HcpMut::HeaderPost,
    ];
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::httpd_core_parse::run_hcp(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::httpd_core_parse::run_hcp(c, crate::httpd_core_parse::HcpMut::Clean),
            crate::httpd_core_parse::run_hcp(c, crate::httpd_core_parse::HcpMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("httpd_core_parse", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_tip_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<TipCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_telnet_iac_proto", seed, budget), tip_gen(), |case: TipCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            if case.inputs.iter().any(|i| i.kind == 0) { a.coverage.insert("server_stream".into()); }
            if case.inputs.iter().any(|i| i.kind == 1) { a.coverage.insert("client_stream".into()); }
            if case.inputs.iter().any(|i| i.kind == 2) { a.coverage.insert("escape".into()); }
            if case.inputs.iter().any(|i| i.kind == 3) { a.coverage.insert("escape_key".into()); }
            if case.inputs.iter().any(|i| i.kind == 4) { a.coverage.insert("parse_target".into()); }
            if case.inputs.iter().any(|i| i.kind == 5) { a.coverage.insert("random_server".into()); }
            if case.inputs.iter().any(|i| i.kind == 6) { a.coverage.insert("random_client".into()); }
            if case.inputs.iter().any(|i| i.kind == 7) { a.coverage.insert("chunk_invariance".into()); }
            if case.inputs.iter().any(|i| i.kind == 0 && i.a == 0) { a.coverage.insert("server_do".into()); }
            if case.inputs.iter().any(|i| i.kind == 1 && i.a == 0) { a.coverage.insert("client_will".into()); }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::telnet_iac_proto::run_tip(&case, crate::telnet_iac_proto::TipMut::Clean) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::telnet_iac_proto::tip_witness_case());
    let modes = crate::telnet_iac_proto::TIP_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::telnet_iac_proto::run_tip(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::telnet_iac_proto::run_tip(c, crate::telnet_iac_proto::TipMut::Clean),
            crate::telnet_iac_proto::run_tip(c, crate::telnet_iac_proto::TipMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("telnet_iac_proto", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}

fn run_pwp_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PwdbCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_pwdb_pwhash", seed, budget), pwdb_gen(), |case: PwdbCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() {
                a.discarded += 1;
                return;
            }
            let mut loads = 0u64;
            let mut lines = 0u64;
            let mut finds = 0u64;
            let mut hashes = 0u64;
            let mut checks = 0u64;
            let mut updates = 0u64;
            for op in &case.ops {
                match op {
                    PwdbOp::Load { .. } | PwdbOp::Unlink => loads += 1,
                    PwdbOp::Ent { .. } => lines += 1,
                    PwdbOp::Find { .. } => finds += 1,
                    PwdbOp::Hash { .. } => hashes += 1,
                    PwdbOp::Check { .. } => checks += 1,
                    PwdbOp::Set { .. } => updates += 1,
                    PwdbOp::Lock { .. } | PwdbOp::NewDir { .. } => {}
                }
            }
            a.coverage.insert(format!("loads_{}", len_bucket(loads)));
            a.coverage.insert(format!("ops_{}", len_bucket(case.ops.len() as u64)));
            if lines > 0 {
                a.coverage.insert("lines".into());
            }
            if finds > 0 {
                a.coverage.insert("finds".into());
            }
            if hashes > 0 {
                a.coverage.insert("hashes".into());
            }
            if checks > 0 {
                a.coverage.insert("checks".into());
            }
            if updates > 0 {
                a.coverage.insert("updates".into());
            }
            if case.ops.iter().any(|op| matches!(op, PwdbOp::Lock { .. } | PwdbOp::NewDir { .. })) {
                a.coverage.insert("fs_gates".into());
            }
            match crate::pwdb_pwhash::run_pwdb(&case, crate::pwdb_pwhash::PwdbMut::Clean) {
                Ok(r) => {
                    if r.passed {
                        a.passed += 1
                    } else {
                        a.failed += 1
                    }
                }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE {
                s.push(case);
            }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    // Guaranteed witness for the primary mutation: a canonical
    // seven-field record parses as shipped and vanishes once the rule
    // needs eight colons.
    stored.insert(
        0,
        PwdbCase::new(vec![
            PwdbOp::Load {
                file: b"root:$rT.0abcdefghijk:0:0:Super User:/root:/bin/msh\n".to_vec(),
            },
            PwdbOp::Ent { off: 0 },
        ]),
    );
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in crate::pwdb_pwhash::PwdbMut::ALL {
            if m == crate::pwdb_pwhash::PwdbMut::Clean {
                continue;
            }
            kill.attempts += 1;
            if let Ok(r) = crate::pwdb_pwhash::run_pwdb(c, m) {
                if !r.passed {
                    kill.killed = true;
                    kill.signature = r.failure_signature.clone();
                    break 'kill;
                }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::pwdb_pwhash::run_pwdb(c, crate::pwdb_pwhash::PwdbMut::Clean),
            crate::pwdb_pwhash::run_pwdb(c, crate::pwdb_pwhash::PwdbMut::Clean),
        ) {
            (Ok(x), Ok(y)) => replay_ok(&x, &y),
            _ => false,
        },
        None => false,
    };
    finish("pwdb_pwhash", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}


fn run_pds_slice(seeds: &[u64], per_seed: u64) -> SliceReport {
    let budget = profile().cases(per_seed);
    let acc = Mutex::new(Acc::default());
    let stored: Mutex<Vec<PdsCase>> = Mutex::new(Vec::new());
    for &seed in seeds {
        check(&config("campaign_pd_stat_contract", seed, budget), pds_gen(), |case: PdsCase| {
            let mut a = acc.lock().unwrap();
            a.run += 1;
            if !case.in_support() { a.discarded += 1; return; }
            for inp in &case.inputs {
                a.coverage.insert(match inp.kind { 0 => "pds_wire".into(), 1 => "pds_sdk_parse".into(), 2 => "pds_errno".into(), _ => "pds_access".into() });
            }
            a.coverage.insert(format!("inputs_{}", len_bucket(case.inputs.len() as u64)));
            match crate::pd_stat::run_pds_clean(&case, false) {
                Ok(r) => { if r.passed { a.passed += 1 } else { a.failed += 1 } }
                Err(_) => a.failed += 1,
            }
            let mut s = stored.lock().unwrap();
            if s.len() < STORE { s.push(case); }
        });
    }
    let mut stored = stored.into_inner().unwrap();
    stored.insert(0, crate::pd_stat::pds_witness_case());
    let modes = crate::pd_stat::PDS_MUTATIONS;
    let mut kill = MutationKill { killed: false, signature: None, attempts: 0 };
    'kill: for c in &stored {
        for m in modes {
            kill.attempts += 1;
            if let Ok(r) = crate::pd_stat::run_pds(c, m) {
                if !r.passed { kill.killed = true; kill.signature = r.failure_signature.clone(); break 'kill; }
            }
        }
    }
    let replay = match stored.first() {
        Some(c) => match (
            crate::pd_stat::run_pds(c, crate::pd_stat::PdsMut::Clean),
            crate::pd_stat::run_pds(c, crate::pd_stat::PdsMut::Clean),
        ) { (Ok(x), Ok(y)) => replay_ok(&x, &y), _ => false },
        None => false,
    };
    finish("pd_stat_contract", seeds, per_seed, Instant::now(), acc.into_inner().unwrap(), Some(kill), replay, None)
}
