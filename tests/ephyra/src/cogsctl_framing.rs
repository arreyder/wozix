//! ROCK Slice 66 `cogsctl_framing` (A2-1363): pin the A2-1360
//! (`19b3c69a`, read-only sibling `a2-1360`) A2CoGS `/bin/cogsctl`
//! framing and parser contracts HOST-side, 0 production guest bytes.
//!
//! The DUT is the real `apps/maux/cogsctl_core.h` (compiled unchanged
//! from a sha256-pinned temp copy) plus the `wait_status`/`read_frame`/
//! `flush_card`/`round_trip`/`parse_uint` functions extracted
//! brace-verbatim from the pinned `apps/maux/cogsctl.c`, driven by a
//! simulated A2CoGS register/FIFO card. Independent Rust models
//! reimplement every wire contract from the A2-1360 report and the
//! A2CoGS Technical Reference; one mutation at a time is applied to the
//! temp copies (never to the tree) and must be killed by the witness.
//!
//! Pinned contracts:
//!
//! * **WIFI_SCAN `$02 -> $82`** reply `count(1)` plus `count` records of
//!   `rssi(1,signed) auth(1) ssid_len(1) ssid`; `ssid_len` 1..32, no
//!   record past the payload, `count <= max`, stable strongest-first
//!   sort (equal RSSI keeps wire order, duplicate names stay separate).
//! * **WIFI_JOIN/SAVE `$03`/`$04 -> $83`/`$84`** request
//!   `ssid_len(1) ssid psk_len(1) psk`; ssid 1..32, psk 0..63 (empty =
//!   open), buffer fit.
//! * **HASH `$30 -> $B0`** request `algo(1) data_len(LE16) data`; 2045
//!   data bytes accepted, 2046 refused, zero-length valid, and the
//!   16-bit frame length never truncates to 8 bits (the A2-1360 fix).
//! * **NETINFO `$08 -> $88`** 29 fixed bytes through `ssid_len`, then
//!   `ssid`, then an optional 6-byte link-layer tail (exact-fit only);
//!   wired = `ssid_len` 0 with `link_state` 2.
//! * **CARD_INFO `$0A -> $8A`** `serial(8) reset(1) clock(LE32)` (13
//!   bytes); **TLS_INFO `$09 -> $89`** `valid verified` then three
//!   length-prefixed strings (`valid=0` still carries all three);
//!   **TIME `$05 -> $85`** `epoch(LE32)`; **LOCALTIME `$0F -> $8F`**
//!   `valid auto secs1904(LE32)`; **format time** subtracts the
//!   1904->1970 offset and refuses pre-1970 1904 input.
//! * **RANDOM `$31 -> $B1`** count 1..255 and `parse_uint` 0..65535.
//! * **Framing**: 16-bit reply length; frames read past `RXMAX` are
//!   consumed but not stored; unsolicited events are skipped by length;
//!   the reply opcode is `command | $80`; `$93` with socket `$FF` is a
//!   refusal carrying the card code; pre-drain caps 200/250; a failed
//!   round trip resets the flush state so the next call resyncs.
//! * **Secret reader** (`cogs_secret_read`): cut-not-split at `cap-1`,
//!   LF/CR terminate, EOF with nothing read is -1, empty key allowed.
//!
//! Checks: `scan`, `join`, `hash`, `net`, `card`, `tls`, `time`, `fmt`,
//! `secret`, `meter`, `parse`, `frame`, `pin` and `replay`.

use crate::case::CcfCase;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// `apps/maux/cogsctl_core.h` at a2-1360 `19b3c69a`.
const CCF_CORE_H_SHA: &str = "2f2cd7dd396ff0f30231160adbb79ae074f495196eb0f58b122cb4bf1b0de465";
/// `apps/maux/cogsctl.c` at a2-1360 `19b3c69a`.
const CCF_C_SHA: &str = "f34d4e822eb02f611da47b334e2aa3fdff2913546e659fc859c5cdbb1c9ec040";
/// `apps/maux/cogsctl_host_test.c` at a2-1360 `19b3c69a`.
const CCF_HOST_TEST_SHA: &str = "66e607e0db366990726b75632ed45c829ff8fc6439fb8b560eb151fc408eb8f6";
/// `os/maux/direct/drv/cogs.s` at a2-1360 `19b3c69a`.
const CCF_DRV_S_SHA: &str = "4de95948ee474646a72ed9fd49d7e44e2832dfb674655808adbbf672afe879f1";

/// Resolve the pinned a2-1360 tree (`$A2_COGS_TREE`, sibling
/// `a2-1360`, then root) by the full pin list, with git-object
/// fallback at the pinned rev so a pruned sibling worktree cannot
/// fail the slice closed (A2-1830).
pub fn ccf_tree() -> Result<PathBuf, String> {
    use crate::pin_tree::PinFile;
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_COGS_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1360"));
    }
    cands.push(root);
    let files = [
        PinFile { rel: "apps/maux/cogsctl_core.h", sha: CCF_CORE_H_SHA },
        PinFile { rel: "apps/maux/cogsctl.c", sha: CCF_C_SHA },
        PinFile { rel: "apps/maux/cogsctl_host_test.c", sha: CCF_HOST_TEST_SHA },
        PinFile { rel: "os/maux/direct/drv/cogs.s", sha: CCF_DRV_S_SHA },
    ];
    crate::pin_tree::resolve_pinned_tree(&cands, "ae85af9e342b8a0542b163a9405014bc390f1f10", &files)
}

/// Extract one `static ... name(...) { ... }` function verbatim
/// (brace-balanced) from `cogsctl.c`.
fn extract_fn(src: &str, name: &str) -> Result<String, String> {
    let at = src.find(&format!(" {name}(")).ok_or_else(|| format!("{name} not found"))?;
    let start = src[..at].rfind("static ").ok_or_else(|| format!("{name} static decl"))?;
    let open = src[start..].find('{').ok_or("no opening brace")? + start;
    let mut depth = 0i32;
    for (i, ch) in src[open..].char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    return Ok(src[start..open + i + 1].to_string());
                }
            }
            _ => {}
        }
    }
    Err(format!("{name} unbalanced"))
}

/// Fail-closed source pins against the pinned a2-1360 bytes.
pub fn ccf_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (h, c, ht, s) = (
        rd("apps/maux/cogsctl_core.h"),
        rd("apps/maux/cogsctl.c"),
        rd("apps/maux/cogsctl_host_test.c"),
        rd("os/maux/direct/drv/cogs.s"),
    );
    let (hs, cs, ss) = (
        String::from_utf8_lossy(&h).into_owned(),
        String::from_utf8_lossy(&c).into_owned(),
        String::from_utf8_lossy(&s).into_owned(),
    );
    vec![
        ("cogsctl_core_h_sha", crate::sha256::sha256_hex(&h) == CCF_CORE_H_SHA),
        ("cogsctl_c_sha", crate::sha256::sha256_hex(&c) == CCF_C_SHA),
        ("cogsctl_host_test_sha", crate::sha256::sha256_hex(&ht) == CCF_HOST_TEST_SHA),
        ("cogs_drv_s_sha", crate::sha256::sha256_hex(&s) == CCF_DRV_S_SHA),
        ("scan_count_cap", hs.contains("if (count > max)")),
        ("scan_ssid_bounds", hs.contains("if (sl == 0 || sl > COGS_SSID_MAX || pos + 3 + sl > len)")),
        ("scan_stable_sort", hs.contains("while (j > 0 && nets[j - 1].rssi < key.rssi)")),
        ("join_bounds", hs.contains("if (sl < 1 || sl > COGS_SSID_MAX || pl > COGS_PSK_MAX)")),
        ("hash_max_2045", hs.contains("#define COGS_HASH_MAX   2045")),
        ("hash_len_le16", hs.contains("buf[2] = (unsigned char)(len >> 8);")),
        ("netinfo_29", hs.contains("if (len < 29)")),
        ("netinfo_tail_exact", hs.contains("if (29 + sl + 6 <= len)")),
        ("tlsinfo_valid", hs.contains("out->valid = p[0];\n    out->verified = p[1];")),
        ("time_len4", hs.contains("if (len < 4)")),
        ("localtime_len6", hs.contains("if (len < 6)")),
        ("format_1904_offset", hs.contains("u -= 2208988800UL;")),
        ("secret_cut", hs.contains("if (n < cap - 1)")),
        ("secret_crlf", hs.contains("if (c == '\\n' || c == '\\r')")),
        ("round_trip_16_bit", cs.contains("static int round_trip(unsigned char op, const unsigned char *p, unsigned n)")),
        ("round_trip_not_8_bit", !cs.contains("static int round_trip(unsigned char op, const unsigned char *p, unsigned char n)")),
        ("frame_len_16_bit", cs.contains("reply_len = h[1] | (unsigned)h[2] << 8;")),
        ("frame_rxmax_store", cs.contains("if (i < RXMAX) reply[i] = b;")),
        ("skip_pre_200", cs.contains("(rd(STATUS) & 0x80) && skipped < 200")),
        ("skip_post_250", cs.contains("while (skipped < 250)")),
        ("reply_op_match", cs.contains("reply_op == (unsigned char)(op | 0x80)")),
        ("refuse_93_ff", cs.contains("reply_op == 0x93 && reply_len >= 2 && reply[0] == 0xFF")),
        ("clean_reset", cs.contains("if (result != OK) clean = 0;")),
        ("flush_ctrl", cs.contains("wr(CONTROL, 0x08);")),
        ("wait_fast", cs.contains("#define WAIT_FAST 2u")),
        ("wait_deferred", cs.contains("#define WAIT_DEFERRED 4000u")),
        ("rand_bounds", cs.contains("v < 1 || v > 255")),
        ("no_echo_prompt", cs.contains("quiet.c_lflag &= (tcflag_t)~ECHO;")),
        ("drv_frame_len16", ss.contains("mb_rlen+1")),
        ("drv_event_skip", ss.contains("cmp #EV_ERROR")),
        ("drv_sock_ff", ss.contains("cmp #$FF")),
        ("drv_skip_cap255", ss.contains("cmp #255")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| ccf_tree().map(|t| ccf_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the pinned sources (temp copies only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum CcfMut {
    Clean,
    ScanOverrun,
    ScanSsidZero,
    ScanSsid33,
    ScanSortReverse,
    ScanSortUnstable,
    ScanCountCap,
    JoinSsidMax,
    JoinPskMax,
    JoinCapOff,
    HashMax,
    HashCapOff,
    HashHiZero,
    TimeShort,
    LocalShort,
    NetSsidOverrun,
    NetSsid33,
    NetTailExact,
    CardShort,
    TlsValid,
    TlsPfxBound,
    FormatPre1970,
    FormatCap,
    SecretCap,
    SecretCr,
    SecretEof,
    RssiBars,
    MeterBars,
    ParseCap,
    FrameLenHi,
    FrameStoreHalf,
    ReplyOpMask,
    RefuseOp,
    RefuseBody,
    RefuseCode,
    SkipPre200,
    SkipPost250,
    TxLenHi,
    RoundTripNarrow,
    CleanReset,
    FlushSkip,
    ReadFramePartial,
}

pub const CCF_MUTATIONS: [CcfMut; 41] = [
    CcfMut::ScanOverrun,
    CcfMut::ScanSsidZero,
    CcfMut::ScanSsid33,
    CcfMut::ScanSortReverse,
    CcfMut::ScanSortUnstable,
    CcfMut::ScanCountCap,
    CcfMut::JoinSsidMax,
    CcfMut::JoinPskMax,
    CcfMut::JoinCapOff,
    CcfMut::HashMax,
    CcfMut::HashCapOff,
    CcfMut::HashHiZero,
    CcfMut::TimeShort,
    CcfMut::LocalShort,
    CcfMut::NetSsidOverrun,
    CcfMut::NetSsid33,
    CcfMut::NetTailExact,
    CcfMut::CardShort,
    CcfMut::TlsValid,
    CcfMut::TlsPfxBound,
    CcfMut::FormatPre1970,
    CcfMut::FormatCap,
    CcfMut::SecretCap,
    CcfMut::SecretCr,
    CcfMut::SecretEof,
    CcfMut::RssiBars,
    CcfMut::MeterBars,
    CcfMut::ParseCap,
    CcfMut::FrameLenHi,
    CcfMut::FrameStoreHalf,
    CcfMut::ReplyOpMask,
    CcfMut::RefuseOp,
    CcfMut::RefuseBody,
    CcfMut::RefuseCode,
    CcfMut::SkipPre200,
    CcfMut::SkipPost250,
    CcfMut::TxLenHi,
    CcfMut::RoundTripNarrow,
    CcfMut::CleanReset,
    CcfMut::FlushSkip,
    CcfMut::ReadFramePartial,
];

const CCF_MUT_COUNT: usize = CCF_MUTATIONS.len() + 1;

impl CcfMut {
    pub fn tag(self) -> &'static str {
        match self {
            CcfMut::Clean => "clean",
            CcfMut::ScanOverrun => "scan-overrun",
            CcfMut::ScanSsidZero => "scan-ssid-zero",
            CcfMut::ScanSsid33 => "scan-ssid-33",
            CcfMut::ScanSortReverse => "scan-sort-reverse",
            CcfMut::ScanSortUnstable => "scan-sort-unstable",
            CcfMut::ScanCountCap => "scan-count-cap",
            CcfMut::JoinSsidMax => "join-ssid-max",
            CcfMut::JoinPskMax => "join-psk-max",
            CcfMut::JoinCapOff => "join-cap-off",
            CcfMut::HashMax => "hash-max",
            CcfMut::HashCapOff => "hash-cap-off",
            CcfMut::HashHiZero => "hash-hi-zero",
            CcfMut::TimeShort => "time-short",
            CcfMut::LocalShort => "local-short",
            CcfMut::NetSsidOverrun => "net-ssid-overrun",
            CcfMut::NetSsid33 => "net-ssid-33",
            CcfMut::NetTailExact => "net-tail-exact",
            CcfMut::CardShort => "card-short",
            CcfMut::TlsValid => "tls-valid",
            CcfMut::TlsPfxBound => "tls-pfx-bound",
            CcfMut::FormatPre1970 => "format-pre-1970",
            CcfMut::FormatCap => "format-cap",
            CcfMut::SecretCap => "secret-cap",
            CcfMut::SecretCr => "secret-cr",
            CcfMut::SecretEof => "secret-eof",
            CcfMut::RssiBars => "rssi-bars",
            CcfMut::MeterBars => "meter-bars",
            CcfMut::ParseCap => "parse-cap",
            CcfMut::FrameLenHi => "frame-len-hi",
            CcfMut::FrameStoreHalf => "frame-store-half",
            CcfMut::ReplyOpMask => "reply-op-mask",
            CcfMut::RefuseOp => "refuse-op",
            CcfMut::RefuseBody => "refuse-body",
            CcfMut::RefuseCode => "refuse-code",
            CcfMut::SkipPre200 => "skip-pre-200",
            CcfMut::SkipPost250 => "skip-post-250",
            CcfMut::TxLenHi => "tx-len-hi",
            CcfMut::RoundTripNarrow => "round-trip-narrow",
            CcfMut::CleanReset => "clean-reset",
            CcfMut::FlushSkip => "flush-skip",
            CcfMut::ReadFramePartial => "read-frame-partial",
        }
    }
    fn index(self) -> usize {
        if matches!(self, CcfMut::Clean) {
            0
        } else {
            CCF_MUTATIONS.iter().position(|m| *m == self).expect("registered mutation") + 1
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

const DRIVER_C: &str = r##"
/* a2-ephyra cogsctl_framing driver (A2-1363): host-compiles the pinned
 * a2-1360 cogsctl_core.h (temp copy) plus wait_status/read_frame/
 * flush_card/round_trip/parse_uint extracted brace-verbatim from the
 * pinned cogsctl.c, against a simulated A2CoGS register/FIFO card.
 * Numeric ops on stdin:
 *   S <max> <hex|->                          -> R <ret> [rssi auth ssidhex]...
 *   J <cap> <ssidhex|-> <pskhex|->           -> R <ret> <hex|->
 *   H <len> <cap>                            -> R <ret> <plen> <lo> <hi> <fnv> <first8|->
 *   N <hex|->                                -> R <ret> <netinfo fields...>
 *   I <hex|->                                -> R <ret> <serialhex> <reset> <clock>
 *   T <hex|->                                -> R <ret> <valid> <verified> <ver> <cipher> <cn>
 *   E <hex|->                                -> R <ret> <secs|->
 *   L <hex|->                                -> R <ret> <valid> <auto> <secs1904|->
 *   G <secs> <from1904> <cap>                -> R <ret> <strhex|->
 *   K <cap> <srchex|->                       -> R <ret> <n|->
 *   M <rssi> <auth>                          -> R <bars> <meterhex> <authname>
 *   P <hex|->                                -> R <ret> <v|->
 *   Q <hex|->                                -> R <ret> <v|->   (rand 1..255 guard)
 *   Z <flags> <prehex|->                     -> R 0            (reset card)
 *   A <hex|->                                -> R 0            (append RX)
 *   F <op> <len> <resphex|->                 -> R <result> <rop> <rlen> <stored> <sfnv>
 *                                                  <card_code> <skipped> <clean>
 *                                                  <tx_frames> <tx_lo> <tx_hi> <tx_plen> <tx_pfnv>
 *   C                                        -> R <flush_ok>
 *   W <mask>                                 -> R <wait_ok>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cogsctl_core.h"

static unsigned unhex(const char *s, unsigned char *out, unsigned cap)
{
    unsigned n = 0;
    if (!strcmp(s, "-")) { out[0] = 0; return 0; }
    while (s[0] && s[1] && n < cap - 1) {
        unsigned v = 0; int k;
        for (k = 0; k < 2; ++k) {
            char c = s[k]; v <<= 4;
            if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        }
        out[n++] = (unsigned char)v; s += 2;
    }
    out[n] = 0;
    return n;
}

static void hexout(const unsigned char *p, unsigned n)
{
    unsigned i;
    if (!n) { printf("-"); return; }
    for (i = 0; i < n; i++) printf("%02x", p[i]);
}

static unsigned h32(const unsigned char *p, unsigned n)
{
    unsigned h = 2166136261u, i;
    for (i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

/* ---- simulated A2CoGS card behind the extracted framing functions ---- */
enum { DATA = 0, STATUS = 1, RXLO = 2, RXHI = 3, CONTROL = 4, ID = 5, VERSION = 6, SYNC = 10 };
enum { OK = 0, NOROOM, NOREPLY, REFUSED, NOSYNC };
#define WAIT_FAST 2u
#define WAIT_DEFERRED 4000u
#define RXMAX COGS_SCAN_BUF
static unsigned wait_rounds = WAIT_FAST;
static unsigned char reply[RXMAX];
static unsigned reply_len;
static unsigned char reply_op, card_code, skipped;
static unsigned clean;

#define RQ_CAP 16384u
static unsigned char rxq[RQ_CAP];
static unsigned rxq_head, rxq_tail;
static int tx_ready_flag = 1, sync_stuck = 0, version_low = 0;
static unsigned char sync_reg = 0;
static unsigned txbuf_n = 0;
static unsigned char txbuf[8192];
static unsigned tx_frames = 0;
static unsigned char tx_lo = 0, tx_hi = 0;
static unsigned tx_plen = 0, tx_pfnv = 0;
static unsigned char respbuf[8192];
static unsigned resp_n = 0;
static int resp_done = 0;

static void rx_push(unsigned char b)
{
    unsigned next = (rxq_tail + 1) % RQ_CAP;
    if (next != rxq_head) { rxq[rxq_tail] = b; rxq_tail = next; }
}

static int rx_pop(void)
{
    int b;
    if (rxq_head == rxq_tail) return -1;
    b = (int)rxq[rxq_head];
    rxq_head = (rxq_head + 1) % RQ_CAP;
    return b;
}

static unsigned char rd(unsigned char reg)
{
    switch (reg) {
    case 0: { int b = rx_pop(); return b < 0 ? 0 : (unsigned char)b; }   /* DATA */
    case 1: return (unsigned char)((rxq_head != rxq_tail ? 0x80 : 0) |
                                   (tx_ready_flag ? 0x40 : 0));         /* STATUS */
    case 5: return 0xA2;                                                /* ID */
    case 6: return (unsigned char)(version_low ? 3 : 5);                /* VERSION */
    case 10: return sync_reg;                                           /* SYNC */
    default: return 0;
    }
}

static void card_wr_data(unsigned char v)
{
    if (txbuf_n < (unsigned)sizeof txbuf) txbuf[txbuf_n++] = v;
    if (txbuf_n >= 3) {
        unsigned len = txbuf[1] | (unsigned)txbuf[2] << 8;
        if (txbuf_n == 3 + len) {
            tx_frames++;
            tx_lo = txbuf[1]; tx_hi = txbuf[2]; tx_plen = len;
            tx_pfnv = h32(txbuf + 3, len);
            if (!resp_done) {
                unsigned i;
                for (i = 0; i < resp_n; i++) rx_push(respbuf[i]);
                resp_done = 1;
            }
            txbuf_n = 0;
        }
    }
    if (txbuf_n >= (unsigned)sizeof txbuf) txbuf_n = 0;
}

static void wr(unsigned char reg, unsigned char v)
{
    switch (reg) {
    case 0: card_wr_data(v); break;                                     /* DATA */
    case 4:                                                             /* CONTROL */
        if ((v & 0x08) != 0) {
            rxq_head = rxq_tail = 0;
            if (!sync_stuck) sync_reg = (unsigned char)(sync_reg ^ 1);
        }
        break;
    default: break;
    }
}

static unsigned char irq_off(void) { return 0; }
static void irq_restore(unsigned char flags) { (void)flags; }

#include "framing.inc"

static unsigned char payload[2112];
static void fill_payload(unsigned len)
{
    unsigned i;
    for (i = 0; i < len && i < (unsigned)sizeof payload; i++)
        payload[i] = (unsigned char)(i * 3 + 1);
}

struct ksrc { const unsigned char *p; unsigned n, at; };
static int knext(void *v)
{
    struct ksrc *s = v;
    return s->at < s->n ? (int)s->p[s->at++] : -1;
}

int main(void)
{
    static char line[65536];
    static char hx[65536];
    static unsigned char pb[32768];
    static char text[512];
    while (fgets(line, sizeof line, stdin)) {
        char op[4] = {0};
        if (sscanf(line, "%3s", op) != 1) continue;
        if (!strcmp(op, "S")) {
            unsigned max = 0, n;
            static struct cogs_scan_net nets[COGS_SCAN_MAX];
            int r, i;
            hx[0] = 0;
            sscanf(line, "%*s %u %65535s", &max, hx);
            n = unhex(hx, pb, sizeof pb);
            r = cogs_scan_parse(pb, n, nets, max);
            if (r < 0) { printf("R -1\n"); }
            else {
                printf("R %d", r);
                for (i = 0; i < r; i++) {
                    printf(" %d %u ", nets[i].rssi, (unsigned)nets[i].auth);
                    hexout((const unsigned char *)nets[i].ssid, nets[i].ssid_len);
                }
                printf("\n");
            }
        } else if (!strcmp(op, "J")) {
            unsigned cap = 0, sn, pn;
            static unsigned char ssid[128], psk[256], buf[512];
            int r;
            hx[0] = 0;
            sscanf(line, "%*s %u %65535s", &cap, hx);
            sn = unhex(hx, ssid, sizeof ssid - 1); ssid[sn] = 0;
            text[0] = 0;
            sscanf(line, "%*s %*u %*s %511s", text);
            pn = unhex(text, psk, sizeof psk - 1); psk[pn] = 0;
            r = cogs_join_build((const char *)ssid, (const char *)psk, buf, cap);
            printf("R %d ", r);
            if (r >= 0) hexout(buf, (unsigned)r);
            else printf("-");
            printf("\n");
        } else if (!strcmp(op, "H")) {
            unsigned len = 0, cap = 0;
            static unsigned char data[70000], hbuf[70000];
            int r;
            sscanf(line, "%*s %u %u", &len, &cap);
            {
                unsigned i;
                for (i = 0; i < len && i < (unsigned)sizeof data; i++)
                    data[i] = (unsigned char)(i * 7 + 3);
            }
            r = cogs_hash_build(data, len, hbuf, cap);
            if (r < 0) { printf("R -1 - - - - -\n"); }
            else {
                unsigned m = (unsigned)r - 3 < 8 ? (unsigned)r - 3 : 8;
                printf("R %d %u %u %u %08x ", r, (unsigned)r, (unsigned)hbuf[1],
                       (unsigned)hbuf[2], h32(hbuf + 3, (unsigned)r - 3));
                hexout(hbuf + 3, m);
                printf("\n");
            }
        } else if (!strcmp(op, "N")) {
            struct cogs_netinfo ni;
            unsigned n;
            int r;
            hx[0] = 0;
            sscanf(line, "%*s %65535s", hx);
            n = unhex(hx, pb, sizeof pb);
            r = cogs_netinfo_parse(pb, n, &ni);
            if (r) { printf("R -1\n"); }
            else {
                printf("R 0 %u %u.%u.%u.%u %u.%u.%u.%u %u.%u.%u.%u %u.%u.%u.%u %u.%u.%u.%u ",
                       ni.link_state,
                       (unsigned)ni.ip[0], (unsigned)ni.ip[1], (unsigned)ni.ip[2], (unsigned)ni.ip[3],
                       (unsigned)ni.mask[0], (unsigned)ni.mask[1], (unsigned)ni.mask[2], (unsigned)ni.mask[3],
                       (unsigned)ni.gw[0], (unsigned)ni.gw[1], (unsigned)ni.gw[2], (unsigned)ni.gw[3],
                       (unsigned)ni.dns1[0], (unsigned)ni.dns1[1], (unsigned)ni.dns1[2], (unsigned)ni.dns1[3],
                       (unsigned)ni.dns2[0], (unsigned)ni.dns2[1], (unsigned)ni.dns2[2], (unsigned)ni.dns2[3]);
                printf("%02x:%02x:%02x:%02x:%02x:%02x %d ",
                       (unsigned)ni.mac[0], (unsigned)ni.mac[1], (unsigned)ni.mac[2],
                       (unsigned)ni.mac[3], (unsigned)ni.mac[4], (unsigned)ni.mac[5], ni.rssi);
                hexout((const unsigned char *)ni.ssid, ni.ssid_len);
                printf(" %u %u %u %u.%u.%u.%u\n", ni.has_ll, ni.ll_active, ni.ll_mode,
                       (unsigned)ni.gs_ip[0], (unsigned)ni.gs_ip[1], (unsigned)ni.gs_ip[2], (unsigned)ni.gs_ip[3]);
            }
        } else if (!strcmp(op, "I")) {
            struct cogs_cardinfo ci;
            unsigned n;
            int r;
            hx[0] = 0;
            sscanf(line, "%*s %65535s", hx);
            n = unhex(hx, pb, sizeof pb);
            r = cogs_cardinfo_parse(pb, n, &ci);
            if (r) { printf("R -1\n"); }
            else {
                printf("R 0 ");
                hexout(ci.serial, 8);
                printf(" %u %lu\n", ci.reset_reason, (unsigned long)ci.clock_hz);
            }
        } else if (!strcmp(op, "T")) {
            struct cogs_tlsinfo t;
            unsigned n;
            int r;
            hx[0] = 0;
            sscanf(line, "%*s %65535s", hx);
            n = unhex(hx, pb, sizeof pb);
            r = cogs_tlsinfo_parse(pb, n, &t);
            if (r) { printf("R -1\n"); }
            else {
                printf("R 0 %u %u ", t.valid, t.verified);
                hexout((const unsigned char *)t.version, (unsigned)strlen(t.version));
                printf(" ");
                hexout((const unsigned char *)t.cipher, (unsigned)strlen(t.cipher));
                printf(" ");
                hexout((const unsigned char *)t.cn, (unsigned)strlen(t.cn));
                printf("\n");
            }
        } else if (!strcmp(op, "E")) {
            unsigned long secs = 0;
            unsigned n;
            hx[0] = 0;
            sscanf(line, "%*s %65535s", hx);
            n = unhex(hx, pb, sizeof pb);
            if (cogs_time_parse(pb, n, &secs)) printf("R -\n");
            else printf("R %lu\n", secs);
        } else if (!strcmp(op, "L")) {
            struct cogs_localtime lt;
            unsigned n;
            hx[0] = 0;
            sscanf(line, "%*s %65535s", hx);
            n = unhex(hx, pb, sizeof pb);
            if (cogs_localtime_parse(pb, n, &lt)) printf("R -1 - -\n");
            else printf("R %u %u %lu\n", lt.valid, lt.auto_sync, lt.secs1904);
        } else if (!strcmp(op, "G")) {
            unsigned long secs = 0;
            unsigned from = 0, cap = 0;
            static char out[64];
            int r;
            sscanf(line, "%*s %lu %u %u", &secs, &from, &cap);
            if (cap > sizeof out) cap = (unsigned)sizeof out;
            r = cogs_format_time(secs, (int)from, out, cap);
            printf("R %d ", r);
            if (r == 0) hexout((const unsigned char *)out, (unsigned)strlen(out));
            else printf("-");
            printf("\n");
        } else if (!strcmp(op, "K")) {
            unsigned cap = 0, n, r;
            static char out[64];
            hx[0] = 0;
            sscanf(line, "%*s %u %65535s", &cap, hx);
            n = unhex(hx, pb, sizeof pb);
            {
                struct ksrc s;
                s.p = pb; s.n = n; s.at = 0;
                r = (unsigned)cogs_secret_read(out, cap, knext, &s);
            }
            printf("R %d ", (int)r);
            if ((int)r >= 0) hexout((const unsigned char *)out, r);
            else printf("-");
            printf("\n");
        } else if (!strcmp(op, "M")) {
            int rssi = 0;
            unsigned auth = 0;
            char meter[COGS_METER_LEN];
            sscanf(line, "%*s %d %u", &rssi, &auth);
            cogs_meter(cogs_rssi_bars(rssi), meter);
            printf("R %u ", cogs_rssi_bars(rssi));
            hexout((const unsigned char *)meter, 5);
            printf(" %s\n", cogs_auth_name((unsigned char)auth));
        } else if (!strcmp(op, "P") || !strcmp(op, "Q")) {
            unsigned v = 0;
            int r;
            hx[0] = 0;
            sscanf(line, "%*s %65535s", hx);
            if (!strcmp(hx, "-")) text[0] = 0;
            else {
                unsigned n = unhex(hx, (unsigned char *)text, sizeof text - 1);
                text[n] = 0;
            }
            r = parse_uint(text, &v);
            if (op[0] == 'Q') {
                if (r || v < 1 || v > 255) printf("R -1 -\n");
                else printf("R 0 %u\n", v);
            } else {
                if (r) printf("R -1 -\n");
                else printf("R 0 %u\n", v);
            }
        } else if (!strcmp(op, "Z")) {
            unsigned flags = 0, n;
            hx[0] = 0;
            sscanf(line, "%*s %u %65535s", &flags, hx);
            rxq_head = rxq_tail = 0;
            n = unhex(hx, pb, sizeof pb);
            {
                unsigned i;
                for (i = 0; i < n; i++) rx_push(pb[i]);
            }
            tx_ready_flag = (flags & 1u) == 0;
            sync_stuck = (flags & 2u) != 0;
            version_low = (flags & 4u) != 0;
            sync_reg = 0; txbuf_n = 0; tx_frames = 0;
            tx_lo = tx_hi = 0; tx_plen = tx_pfnv = 0;
            resp_n = 0; resp_done = 0; clean = 0;
            wait_rounds = WAIT_FAST;
            reply_len = 0; reply_op = 0; card_code = 0; skipped = 0;
            printf("R 0\n");
        } else if (!strcmp(op, "A")) {
            unsigned n;
            hx[0] = 0;
            sscanf(line, "%*s %65535s", hx);
            n = unhex(hx, pb, sizeof pb);
            {
                unsigned i;
                for (i = 0; i < n; i++) rx_push(pb[i]);
            }
            printf("R 0\n");
        } else if (!strcmp(op, "F")) {
            unsigned o = 0, len = 0, stored;
            int r;
            hx[0] = 0;
            sscanf(line, "%*s %u %u %65535s", &o, &len, hx);
            resp_n = unhex(hx, respbuf, sizeof respbuf);
            resp_done = 0;
            fill_payload(len);
            r = round_trip((unsigned char)o, payload, len);
            stored = reply_len > RXMAX ? RXMAX : reply_len;
            printf("R %d %u %u %u %08x %u %u %u %u %u %u %u %08x\n",
                   r, (unsigned)reply_op, reply_len, stored, h32(reply, stored),
                   (unsigned)card_code, (unsigned)skipped, clean,
                   tx_frames, (unsigned)tx_lo, (unsigned)tx_hi, tx_plen, tx_pfnv);
        } else if (!strcmp(op, "C")) {
            printf("R %d\n", flush_card());
        } else if (!strcmp(op, "W")) {
            unsigned mask = 0;
            sscanf(line, "%*s %u", &mask);
            printf("R %d\n", wait_status((unsigned char)mask));
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: CcfMut) -> Result<PathBuf, String> {
    let tree = ccf_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-ccf-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let rd = |rel: &str| -> Result<String, String> {
        let p = tree.join(rel);
        std::fs::read_to_string(&p).map_err(|e| format!("read {}: {e}", p.display()))
    };
    let mut core = rd("apps/maux/cogsctl_core.h")?;
    let csrc = rd("apps/maux/cogsctl.c")?;
    let mut frame = format!(
        "{}\n{}\n{}\n{}\n{}\n",
        extract_fn(&csrc, "wait_status")?,
        extract_fn(&csrc, "read_frame")?,
        extract_fn(&csrc, "flush_card")?,
        extract_fn(&csrc, "round_trip")?,
        extract_fn(&csrc, "parse_uint")?,
    );
    // The 6502 `unsigned` is 16-bit; on a 32-bit host the flush poll
    // counter would spin 2^32 times on a stuck SYNC. Normalize only that
    // counter (verified unique) so the host DUT keeps the 6502 loop
    // budget; every other extracted byte stays verbatim.
    frame = patch(&frame, "unsigned n = 0;", "unsigned short n = 0;", "flush-width")?;
    let mut framing_mut = false;
    match mode {
        CcfMut::Clean => {}
        CcfMut::ScanOverrun => {
            core = patch(&core, "pos + 3 + sl > len", "pos + 3 + sl >= len /* A2-1363 */", "ScanOverrun")?;
        }
        CcfMut::ScanSsidZero => {
            core = patch(
                &core,
                "if (sl == 0 || sl > COGS_SSID_MAX || pos + 3 + sl > len)",
                "if (sl > COGS_SSID_MAX || pos + 3 + sl > len) /* A2-1363 */",
                "ScanSsidZero",
            )?;
        }
        CcfMut::ScanSsid33 => {
            core = patch(
                &core,
                "if (sl == 0 || sl > COGS_SSID_MAX || pos + 3 + sl > len)",
                "if (sl == 0 || sl > COGS_SSID_MAX + 1 || pos + 3 + sl > len) /* A2-1363 */",
                "ScanSsid33",
            )?;
        }
        CcfMut::ScanSortReverse => {
            core = patch(&core, "nets[j - 1].rssi < key.rssi", "nets[j - 1].rssi > key.rssi /* A2-1363 */", "ScanSortReverse")?;
        }
        CcfMut::ScanSortUnstable => {
            core = patch(&core, "nets[j - 1].rssi < key.rssi", "nets[j - 1].rssi <= key.rssi /* A2-1363 */", "ScanSortUnstable")?;
        }
        CcfMut::ScanCountCap => {
            core = patch(&core, "if (count > max)", "if (count > max + 1) /* A2-1363 */", "ScanCountCap")?;
        }
        CcfMut::JoinSsidMax => {
            core = patch(
                &core,
                "if (sl < 1 || sl > COGS_SSID_MAX || pl > COGS_PSK_MAX)",
                "if (sl < 1 || sl >= COGS_SSID_MAX || pl > COGS_PSK_MAX) /* A2-1363 */",
                "JoinSsidMax",
            )?;
        }
        CcfMut::JoinPskMax => {
            core = patch(
                &core,
                "if (sl < 1 || sl > COGS_SSID_MAX || pl > COGS_PSK_MAX)",
                "if (sl < 1 || sl > COGS_SSID_MAX || pl >= COGS_PSK_MAX) /* A2-1363 */",
                "JoinPskMax",
            )?;
        }
        CcfMut::JoinCapOff => {
            core = patch(&core, "if (cap < 2 + sl + pl)", "if (cap < 2 + sl + pl + 1) /* A2-1363 */", "JoinCapOff")?;
        }
        CcfMut::HashMax => {
            core = patch(&core, "if (len > COGS_HASH_MAX || cap < 3 + len)", "if (len > COGS_HASH_MAX + 1 || cap < 3 + len) /* A2-1363 */", "HashMax")?;
        }
        CcfMut::HashCapOff => {
            core = patch(&core, "if (len > COGS_HASH_MAX || cap < 3 + len)", "if (len > COGS_HASH_MAX || cap < 2 + len) /* A2-1363 */", "HashCapOff")?;
        }
        CcfMut::HashHiZero => {
            core = patch(&core, "buf[2] = (unsigned char)(len >> 8);", "buf[2] = 0; /* A2-1363 */", "HashHiZero")?;
        }
        CcfMut::TimeShort => {
            core = patch(&core, "if (len < 4)", "if (len < 3) /* A2-1363 */", "TimeShort")?;
        }
        CcfMut::LocalShort => {
            core = patch(&core, "if (len < 6)", "if (len < 5) /* A2-1363 */", "LocalShort")?;
        }
        CcfMut::NetSsidOverrun => {
            core = patch(&core, "if (sl > COGS_SSID_MAX || 29 + sl > len)", "if (sl > COGS_SSID_MAX) /* A2-1363 */", "NetSsidOverrun")?;
        }
        CcfMut::NetSsid33 => {
            core = patch(&core, "if (sl > COGS_SSID_MAX || 29 + sl > len)", "if (sl > COGS_SSID_MAX + 1 || 29 + sl > len) /* A2-1363 */", "NetSsid33")?;
        }
        CcfMut::NetTailExact => {
            core = patch(&core, "if (29 + sl + 6 <= len)", "if (29 + sl + 6 < len) /* A2-1363 */", "NetTailExact")?;
        }
        CcfMut::CardShort => {
            core = patch(&core, "if (len < 13)", "if (len < 12) /* A2-1363 */", "CardShort")?;
        }
        CcfMut::TlsValid => {
            core = patch(
                &core,
                "out->valid = p[0];\n    out->verified = p[1];",
                "out->valid = 1; /* A2-1363 */\n    out->verified = p[1];",
                "TlsValid",
            )?;
        }
        CcfMut::TlsPfxBound => {
            core = patch(&core, "if (*pos + n > len)", "if (*pos + n > len + 1) /* A2-1363 */", "TlsPfxBound")?;
        }
        CcfMut::FormatPre1970 => {
            core = patch(&core, "if (u < 2208988800UL)", "if (u < 2208988799UL) /* A2-1363 */", "FormatPre1970")?;
        }
        CcfMut::FormatCap => {
            core = patch(&core, "if (cap < 20)", "if (cap < 19) /* A2-1363 */", "FormatCap")?;
        }
        CcfMut::SecretCap => {
            core = patch(&core, "if (n < cap - 1)", "if (n < cap) /* A2-1363 */", "SecretCap")?;
        }
        CcfMut::SecretCr => {
            core = patch(&core, "if (c == '\\n' || c == '\\r')", "if (c == '\\n') /* A2-1363 */", "SecretCr")?;
        }
        CcfMut::SecretEof => {
            core = patch(
                &core,
                "if (c < 0) {\n            if (!n)\n                return -1;",
                "if (c < 0) {\n            if (0) /* A2-1363 */\n                return -1;",
                "SecretEof",
            )?;
        }
        CcfMut::RssiBars => {
            core = patch(&core, "if (rssi >= -50)", "if (rssi >= -49) /* A2-1363 */", "RssiBars")?;
        }
        CcfMut::MeterBars => {
            core = patch(&core, "out[i] = i < bars ? '#' : '.';", "out[i] = i <= bars ? '#' : '.'; /* A2-1363 */", "MeterBars")?;
        }
        CcfMut::ParseCap => {
            frame = patch(&frame, "if (v > 65535UL)", "if (v > 6553UL) /* A2-1363 */", "ParseCap")?;
            framing_mut = true;
        }
        CcfMut::FrameLenHi => {
            frame = patch(&frame, "reply_len = h[1] | (unsigned)h[2] << 8;", "reply_len = h[1]; /* A2-1363 */", "FrameLenHi")?;
            framing_mut = true;
        }
        CcfMut::FrameStoreHalf => {
            frame = patch(&frame, "if (i < RXMAX) reply[i] = b;", "if (i < RXMAX / 2) reply[i] = b; /* A2-1363 */", "FrameStoreHalf")?;
            framing_mut = true;
        }
        CcfMut::ReplyOpMask => {
            frame = patch(
                &frame,
                "if (reply_op == (unsigned char)(op | 0x80)) { result = OK; goto out; }",
                "if (reply_op == op) { result = OK; goto out; } /* A2-1363 */",
                "ReplyOpMask",
            )?;
            framing_mut = true;
        }
        CcfMut::RefuseOp => {
            frame = patch(&frame, "reply_op == 0x93 && reply_len >= 2", "reply_op == 0x92 && reply_len >= 2 /* A2-1363 */", "RefuseOp")?;
            framing_mut = true;
        }
        CcfMut::RefuseBody => {
            frame = patch(&frame, "reply[0] == 0xFF", "reply[0] == 0xFE /* A2-1363 */", "RefuseBody")?;
            framing_mut = true;
        }
        CcfMut::RefuseCode => {
            frame = patch(&frame, "card_code = reply[1];", "card_code = reply[0]; /* A2-1363 */", "RefuseCode")?;
            framing_mut = true;
        }
        CcfMut::SkipPre200 => {
            frame = patch(&frame, "&& skipped < 200", "&& skipped < 20 /* A2-1363 */", "SkipPre200")?;
            framing_mut = true;
        }
        CcfMut::SkipPost250 => {
            frame = patch(&frame, "while (skipped < 250)", "while (skipped < 25) /* A2-1363 */", "SkipPost250")?;
            framing_mut = true;
        }
        CcfMut::TxLenHi => {
            frame = patch(&frame, "wr(DATA, n >> 8);", "wr(DATA, 0); /* A2-1363 */", "TxLenHi")?;
            framing_mut = true;
        }
        CcfMut::RoundTripNarrow => {
            frame = patch(
                &frame,
                "static int round_trip(unsigned char op, const unsigned char *p, unsigned n)",
                "static int round_trip(unsigned char op, const unsigned char *p, unsigned char n) /* A2-1363 */",
                "RoundTripNarrow",
            )?;
            framing_mut = true;
        }
        CcfMut::CleanReset => {
            frame = patch(&frame, "if (result != OK) clean = 0;", "/* A2-1363 */;", "CleanReset")?;
            framing_mut = true;
        }
        CcfMut::FlushSkip => {
            frame = patch(&frame, "if (!clean) {", "if (0) { /* A2-1363 */", "FlushSkip")?;
            framing_mut = true;
        }
        CcfMut::ReadFramePartial => {
            frame = patch(
                &frame,
                "        if (!wait_status(0x80)) return -1;\n        h[i] = rd(DATA);",
                "        if (!wait_status(0x80)) return -1;\n        h[i] = rd(DATA); if (i == 1) return -1; /* A2-1363 */",
                "ReadFramePartial",
            )?;
            framing_mut = true;
        }
    }
    let _ = framing_mut;
    std::fs::write(dir.join("cogsctl_core.h"), &core).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("framing.inc"), &frame).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("ccf_driver");
    let st = Command::new(&gcc)
        .args([
            "-std=c99", "-O1", "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie",
        ])
        .arg("-I").arg(&dir)
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc cogsctl_framing ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: CcfMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; CCF_MUT_COUNT] =
        [const { OnceLock::new() }; CCF_MUT_COUNT];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- pinned scenario tables (shared by the input writer and the models) ----

fn hexs(bytes: &[u8]) -> String {
    if bytes.is_empty() { "-".to_string() } else { bytes.iter().map(|b| format!("{b:02x}")).collect() }
}

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn ev(kind: u8, body: &[u8]) -> Vec<u8> {
    let mut v = vec![kind, (body.len() & 0xFF) as u8, (body.len() >> 8) as u8];
    v.extend_from_slice(body);
    v
}

fn huge_reply(len: usize, seed: u8) -> Vec<u8> {
    let mut v = vec![0x82, (len & 0xFF) as u8, (len >> 8) as u8];
    for i in 0..len {
        v.push(((i as u32 * 5 + seed as u32) & 0xFF) as u8);
    }
    v
}

/// WIFI_SCAN vectors: (payload, max).
pub const CCF_SCAN: [(&[u8], u8); 9] = [
    (&[0x00], 64),
    (&[3, 0xAF, 1, 3, b'F', b'a', b'r', 0xD3, 1, 4, b'N', b'e', b'a', b'r', 0xBD, 0, 4, b'O', b'p', b'e', b'n'], 64),
    (&[2, 0xCE, 0, 3, b'A', b'A', b'A', 0xCE, 1, 3, b'B', b'B', b'B'], 64),
    (&[2, 0xD8, 1, 3, b'D', b'u', b'p', 0xBA, 1, 3, b'D', b'u', b'p'], 64),
    (&[1, 0xCE, 0, 0], 64),
    (&[1, 0xCE, 0, 33, b'x', b'x', b'x'], 64),
    (&[1, 0xCE, 0, 4, b'x'], 64),
    (&[3, 0xAF, 1, 3, b'F', b'a', b'r', 0xD3, 1, 4, b'N', b'e', b'a', b'r', 0xBD, 0, 4, b'O', b'p', b'e', b'n'], 2),
    (&[1, 0xCE, 0, 33, b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a', b'a'], 64),
];

/// WIFI_JOIN/WIFI_SAVE vectors: (ssid, psk, cap).
pub fn ccf_join(i: u8) -> (Vec<u8>, Vec<u8>, u32) {
    match i {
        0 => (b"Home".to_vec(), b"secret".to_vec(), 128),
        1 => (b"Open".to_vec(), b"".to_vec(), 128),
        2 => (b"".to_vec(), b"x".to_vec(), 128),
        3 => (vec![b'a'; 32], vec![b'p'; 63], 128),
        4 => (vec![b'a'; 33], b"".to_vec(), 128),
        5 => (b"x".to_vec(), vec![b'p'; 64], 128),
        6 => (b"Home".to_vec(), b"secret".to_vec(), 11),
        _ => (b"a".to_vec(), b"b".to_vec(), 4),
    }
}
pub const CCF_JOIN_COUNT: u8 = 8;

/// HASH vectors: (data len, cap).
pub const CCF_HASH: [(u32, u32); 6] = [(0, 1024), (4, 64), (300, 1024), (2045, 4096), (2046, 4096), (4, 6)];

/// NETINFO reply vectors.
pub fn ccf_net(i: u8) -> Vec<u8> {
    let mut p = Vec::new();
    if i < 3 {
        p.push(2);
        match i {
            0 => {
                p.extend_from_slice(&[203, 0, 113, 42]);
                p.extend_from_slice(&[255, 255, 255, 0]);
                p.extend_from_slice(&[203, 0, 113, 1]);
                p.extend_from_slice(&[8, 8, 8, 8]);
                p.extend_from_slice(&[0, 0, 0, 0]);
                p.extend_from_slice(&[0x02, 0xA2, 0x00, 0x00, 0x00, 0x01]);
                p.push(0xCC); // -52
                p.push(4);
                p.extend_from_slice(b"Home");
                p.extend_from_slice(&[1, 0x80, 10, 42, 0, 2]);
            }
            1 => {
                p.extend_from_slice(&[203, 0, 113, 5]);
                p.extend_from_slice(&[255, 255, 255, 0]);
                p.extend_from_slice(&[203, 0, 113, 1]);
                p.extend_from_slice(&[1, 1, 1, 1]);
                p.extend_from_slice(&[0, 0, 0, 0]);
                p.extend_from_slice(&[0x02, 0x00, 0x00, 0x00, 0x00, 0x00]);
                p.push(0xD8); // -40
                p.push(4);
                p.extend_from_slice(b"Wired");
            }
            _ => {
                p.extend_from_slice(&[203, 0, 113, 2]);
                p.extend_from_slice(&[255, 255, 0, 0]);
                p.extend_from_slice(&[203, 0, 113, 1]);
                p.extend_from_slice(&[9, 9, 9, 9]);
                p.extend_from_slice(&[1, 0, 0, 1]);
                p.extend_from_slice(&[0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF]);
                p.push(0x9C); // -100
                p.push(0);    // wired
                p.push(0);    // ll_active
                p.push(0x01); // ll_mode
                p.extend_from_slice(&[203, 0, 113, 9]);
            }
        }
        return p;
    }
    match i {
        3 => vec![0; 28],
        4 => {
            let mut v = ccf_net(0);
            v.truncate(29 + 4 - 1);
            v
        }
        5 => {
            let mut v = ccf_net(0);
            v.truncate(29);
            v[28] = 33;
            v.extend_from_slice(&[b'a'; 33]);
            v
        }
        _ => {
            let mut v = ccf_net(0);
            v.truncate(29 + 4 + 5); // partial link-layer tail
            v
        }
    }
}
pub const CCF_NET_COUNT: u8 = 7;

/// CARD_INFO vectors (13 valid bytes, 12 truncated).
pub fn ccf_card(i: u8) -> Vec<u8> {
    match i {
        0 => {
            let mut p = b"C0GS0001".to_vec();
            p.push(3);
            p.extend_from_slice(&[0x00, 0x36, 0x00, 0x00]);
            p
        }
        _ => {
            let mut p = b"C0GS0001".to_vec();
            p.extend_from_slice(&[3, 0x36, 0x00, 0x00]);
            p.truncate(12);
            p
        }
    }
}
pub const CCF_CARD_COUNT: u8 = 2;

/// TLS_INFO vectors.
pub fn ccf_tls(i: u8) -> Vec<u8> {
    fn pfx(out: &mut Vec<u8>, s: &[u8]) {
        out.push(s.len() as u8);
        out.extend_from_slice(s);
    }
    let mut p = Vec::new();
    match i {
        0 => {
            p.extend_from_slice(&[1, 1]);
            pfx(&mut p, b"TLSv1.2");
            pfx(&mut p, b"AESGX");
            pfx(&mut p, b"a.c");
        }
        1 => {
            p.extend_from_slice(&[0, 0]);
            pfx(&mut p, b"");
            pfx(&mut p, b"");
            pfx(&mut p, b"");
        }
        2 => {
            p.extend_from_slice(&[1, 1]);
            pfx(&mut p, b"TLSv1.2");
            pfx(&mut p, b"AESGX");
            pfx(&mut p, b"a.c");
            p.pop();
        }
        3 => {
            p.extend_from_slice(&[1, 1]);
            pfx(&mut p, b"TLSv1.2");
            pfx(&mut p, b"AESGX");
        }
        _ => {
            p.extend_from_slice(&[1, 0]);
            let long = vec![b'c'; 150];
            pfx(&mut p, &long);
        }
    }
    p
}
pub const CCF_TLS_COUNT: u8 = 5;

/// TIME/LOCALTIME vectors: (op is time, payload).
pub fn ccf_time(i: u8) -> (bool, Vec<u8>) {
    match i {
        0 => (true, vec![0x40, 0xE2, 0x01, 0x00]),
        1 => (false, vec![1, 1, 0x00, 0x00, 0x00, 0x80]),
        2 => (true, vec![0x40, 0xE2, 0x01]),
        3 => (false, vec![1, 1, 0x00, 0x00, 0x00]),
        _ => (true, vec![0x40, 0xE2, 0x01, 0x00]),
    }
}
pub const CCF_TIME_COUNT: u8 = 4;

/// format-time vectors: (secs, from1904, cap).
pub const CCF_FMT: [(u32, u8, u32); 7] = [
    (0, 0, 24),
    (1234567890, 0, 24),
    (2208988800, 1, 24),
    (2208988800 + 3600, 1, 24),
    (2208988799, 1, 24),
    (0, 0, 19),
    (4294967295, 0, 24),
];

/// secret-reader vectors: (source bytes, cap).
pub const CCF_SEC: [(&[u8], u32); 8] = [
    (b"hunter2\n", 16),
    (b"\n", 16),
    (b"no-newline", 16),
    (b"0123456789abcdefgh\n", 16),
    (b"", 16),
    (b"a\rb\n", 16),
    (b"x\n", 1),
    (b"x\n", 0),
];

/// meter vectors: (rssi, auth).
pub const CCF_METER: [(i32, u8); 11] = [
    (-30, 0),
    (-50, 1),
    (-51, 0),
    (-60, 1),
    (-61, 0),
    (-70, 1),
    (-71, 0),
    (-80, 1),
    (-81, 0),
    (-90, 1),
    (-91, 0),
];

/// parse_uint / rand guard vectors (text).
pub const CCF_PARSE: [&str; 12] = [
    "", "0", "1", "16", "255", "256", "65535", "65536", "999999", "12x", "-5", "007",
];

const CCF_FRAME_COUNT: u8 = 19;
const F_TX_FULL: u8 = 1;
const F_SYNC_STUCK: u8 = 2;
const F_VERSION_LOW: u8 = 4;

struct FrameCall {
    op: u8,
    len: u32,
    resp: Vec<u8>,
}

struct FrameScen {
    flags: u8,
    pre: Vec<u8>,
    mid: Vec<u8>,
    calls: Vec<FrameCall>,
}

fn frame_scen(i: u8) -> Option<FrameScen> {
    let ev97_0 = ev(0x97, &[]);
    let reply82_2 = vec![0x82, 2, 0, 0xDE, 0xAD];
    let reply82_1 = vec![0x82, 1, 0, 0x01];
    let refuse = vec![0x93, 2, 0, 0xFF, 0x07];
    let ev93x = vec![0x93, 3, 0, 0x02, 0x09, b'x'];
    let digest = {
        let mut v = vec![0xB0, 0x20, 0x00];
        for i in 0..32u8 {
            v.push(i);
        }
        v
    };
    let c = |op: u8, len: u32, resp: Vec<u8>| FrameCall { op, len, resp };
    let scen = match i {
        0 => FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, reply82_2)] },
        1 => {
            let mut resp = ev(0x94, &[1, 2, 3, 4, 5]);
            resp.extend(ev(0x97, &[]));
            resp.extend(reply82_2.clone());
            FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, resp)] }
        }
        2 => FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, refuse)] },
        3 => {
            let mut resp = ev93x.clone();
            resp.extend(reply82_1.clone());
            FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, resp)] }
        }
        4 => FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, vec![])] },
        5 => FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, huge_reply(2242, 1))] },
        6 => FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, huge_reply(2048, 2))] },
        7 => FrameScen { flags: F_SYNC_STUCK, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, reply82_1.clone())] },
        8 => FrameScen { flags: F_TX_FULL, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, reply82_1.clone())] },
        9 => FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, vec![0x82])] },
        10 => {
            let mut resp = Vec::new();
            for _ in 0..260 {
                resp.extend(ev97_0.clone());
            }
            resp.extend(reply82_1.clone());
            FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, resp)] }
        }
        11 => {
            let mut pre = Vec::new();
            for _ in 0..30 {
                pre.extend(ev97_0.clone());
            }
            pre.extend(reply82_1.clone());
            FrameScen { flags: 0, pre, mid: vec![], calls: vec![c(0x02, 0, vec![])] }
        }
        12 => {
            let mut resp = Vec::new();
            for _ in 0..30 {
                resp.extend(ev97_0.clone());
            }
            resp.extend(reply82_1.clone());
            FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, resp)] }
        }
        13 => FrameScen {
            flags: 0,
            pre: vec![],
            mid: ev(0x97, b"xy"),
            calls: vec![c(0x02, 0, vec![]), c(0x02, 0, reply82_1.clone())],
        },
        14 => FrameScen { flags: F_VERSION_LOW | F_SYNC_STUCK, pre: vec![], mid: vec![], calls: vec![c(0x02, 0, reply82_1.clone())] },
        15 => FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x30, 2048, digest)] },
        16 => FrameScen { flags: 0, pre: vec![], mid: vec![], calls: vec![c(0x30, 2048, huge_reply(2242, 3))] },
        17 => {
            let mut pre = Vec::new();
            for _ in 0..100 {
                pre.extend(ev97_0.clone());
            }
            FrameScen { flags: 0, pre, mid: vec![], calls: vec![c(0x02, 0, reply82_1.clone())] }
        }
        _ => {
            // A second call with 30 events plus a stale reply already
            // queued: the clean client drains them all (31) before the
            // send; a 20-frame pre-drain cap leaves the reply in place
            // for the post-send loop to match.
            let mut mid = Vec::new();
            for _ in 0..30 {
                mid.extend(ev97_0.clone());
            }
            mid.extend(reply82_1.clone());
            FrameScen {
                flags: 0,
                pre: vec![],
                mid,
                calls: vec![c(0x02, 0, reply82_1.clone()), c(0x02, 0, vec![])],
            }
        }
    };
    Some(scen)
}

// ---- independent Rust reference models (from the A2-1360 contracts) ----

#[derive(Clone, Debug, PartialEq)]
struct ScanNet {
    rssi: i32,
    auth: u8,
    ssid: Vec<u8>,
}

fn scan_model(p: &[u8], max: u32) -> Option<Vec<ScanNet>> {
    if p.len() < 1 {
        return None;
    }
    let count = p[0] as u32;
    if count > max {
        return None;
    }
    let mut nets: Vec<ScanNet> = Vec::new();
    let mut pos = 1usize;
    for _ in 0..count {
        if pos + 3 > p.len() {
            return None;
        }
        let sl = p[pos + 2] as u32;
        if sl == 0 || sl > 32 || pos + 3 + sl as usize > p.len() {
            return None;
        }
        nets.push(ScanNet {
            rssi: p[pos] as i8 as i32,
            auth: p[pos + 1],
            ssid: p[pos + 3..pos + 3 + sl as usize].to_vec(),
        });
        pos += 3 + sl as usize;
    }
    for i in 1..nets.len() {
        let key = nets[i].clone();
        let mut j = i;
        while j > 0 && nets[j - 1].rssi < key.rssi {
            nets[j] = nets[j - 1].clone();
            j -= 1;
        }
        nets[j] = key;
    }
    Some(nets)
}

fn join_model(ssid: &[u8], psk: &[u8], cap: u32) -> Option<Vec<u8>> {
    let sl = ssid.len() as u32;
    let pl = psk.len() as u32;
    if !(1..=32).contains(&sl) || pl > 63 {
        return None;
    }
    if cap < 2 + sl + pl {
        return None;
    }
    let mut buf = Vec::with_capacity((2 + sl + pl) as usize);
    buf.push(sl as u8);
    buf.extend_from_slice(ssid);
    buf.push(pl as u8);
    buf.extend_from_slice(psk);
    Some(buf)
}

fn hash_model(len: u32, cap: u32) -> Option<(u32, Vec<u8>)> {
    if len > 2045 || cap < 3 + len {
        return None;
    }
    let mut buf = Vec::new();
    buf.push(0u8);
    buf.push((len & 0xFF) as u8);
    buf.push((len >> 8) as u8);
    for i in 0..len {
        buf.push(((i as u32 * 7 + 3) & 0xFF) as u8);
    }
    Some((3 + len, buf))
}

#[derive(Default, Clone, Debug, PartialEq)]
struct NetInfo {
    link_state: u32,
    ip: [u8; 4],
    mask: [u8; 4],
    gw: [u8; 4],
    dns1: [u8; 4],
    dns2: [u8; 4],
    mac: [u8; 6],
    rssi: i32,
    ssid: Vec<u8>,
    has_ll: bool,
    ll_active: u32,
    ll_mode: u32,
    gs_ip: [u8; 4],
}

fn netinfo_model(p: &[u8]) -> Option<NetInfo> {
    if p.len() < 29 {
        return None;
    }
    let mut o = NetInfo::default();
    o.link_state = p[0] as u32;
    o.ip.copy_from_slice(&p[1..5]);
    o.mask.copy_from_slice(&p[5..9]);
    o.gw.copy_from_slice(&p[9..13]);
    o.dns1.copy_from_slice(&p[13..17]);
    o.dns2.copy_from_slice(&p[17..21]);
    o.mac.copy_from_slice(&p[21..27]);
    o.rssi = p[27] as i8 as i32;
    let sl = p[28] as u32;
    if sl > 32 || 29 + sl as usize > p.len() {
        return None;
    }
    o.ssid = p[29..29 + sl as usize].to_vec();
    if 29 + sl as usize + 6 <= p.len() {
        o.ll_active = p[29 + sl as usize] as u32;
        o.ll_mode = p[30 + sl as usize] as u32;
        o.gs_ip.copy_from_slice(&p[31 + sl as usize..35 + sl as usize]);
        o.has_ll = true;
    }
    Some(o)
}

fn cardinfo_model(p: &[u8]) -> Option<([u8; 8], u32, u32)> {
    if p.len() < 13 {
        return None;
    }
    let mut serial = [0u8; 8];
    serial.copy_from_slice(&p[0..8]);
    let reset = p[8] as u32;
    let clock = p[9] as u32 | (p[10] as u32) << 8 | (p[11] as u32) << 16 | (p[12] as u32) << 24;
    Some((serial, reset, clock))
}

fn tls_pfx(p: &[u8], pos: &mut usize, cap: usize) -> Option<Vec<u8>> {
    if *pos + 1 > p.len() {
        return None;
    }
    let n = p[*pos] as usize;
    *pos += 1;
    if *pos + n > p.len() {
        return None;
    }
    let start = *pos;
    *pos += n;
    let take = n.min(cap - 1);
    Some(p[start..start + take].to_vec())
}

fn tlsinfo_model(p: &[u8]) -> Option<(u32, u32, Vec<u8>, Vec<u8>, Vec<u8>)> {
    if p.len() < 2 {
        return None;
    }
    let valid = p[0] as u32;
    let verified = p[1] as u32;
    let mut pos = 2usize;
    let version = tls_pfx(p, &mut pos, 24)?;
    let cipher = tls_pfx(p, &mut pos, 64)?;
    let cn = tls_pfx(p, &mut pos, 128)?;
    Some((valid, verified, version, cipher, cn))
}

fn time_model(p: &[u8]) -> Option<u32> {
    if p.len() < 4 {
        return None;
    }
    Some(p[0] as u32 | (p[1] as u32) << 8 | (p[2] as u32) << 16 | (p[3] as u32) << 24)
}

fn localtime_model(p: &[u8]) -> Option<(u32, u32, u32)> {
    if p.len() < 6 {
        return None;
    }
    let secs = p[2] as u32 | (p[3] as u32) << 8 | (p[4] as u32) << 16 | (p[5] as u32) << 24;
    Some((p[0] as u32, p[1] as u32, secs))
}

fn civil_from_days(z: i64) -> (i64, u32, u32) {
    let z = z + 719468;
    let era = (if z >= 0 { z } else { z - 146096 }) / 146097;
    let doe = (z - era * 146097) as u32;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let y = yoe as i64 + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    (y + if m <= 2 { 1 } else { 0 }, m, d)
}

fn format_model(secs: u32, from1904: bool, cap: u32) -> Option<String> {
    let mut u = secs as i64;
    if from1904 {
        if (u as u64) < 2208988800 {
            return None;
        }
        u -= 2208988800;
    }
    let days = u / 86400;
    let rem = u % 86400;
    let hh = (rem / 3600) as u32;
    let rem = rem % 3600;
    let mi = (rem / 60) as u32;
    let ss = (rem % 60) as u32;
    let (y, mo, d) = civil_from_days(days);
    if cap < 20 {
        return None;
    }
    Some(format!(
        "{:04}-{:02}-{:02} {:02}:{:02}:{:02}",
        y, mo, d, hh, mi, ss
    ))
}

fn secret_model(src: &[u8], cap: u32) -> Option<Vec<u8>> {
    if cap == 0 {
        return None;
    }
    let mut out = Vec::new();
    let mut at = 0usize;
    loop {
        if at >= src.len() {
            if out.is_empty() {
                return None;
            }
            break;
        }
        let c = src[at];
        at += 1;
        if c == b'\n' || c == b'\r' {
            break;
        }
        if out.len() as u32 + 1 < cap {
            out.push(c);
        }
    }
    Some(out)
}

fn bars_model(rssi: i32) -> u32 {
    if rssi >= -50 {
        5
    } else if rssi >= -60 {
        4
    } else if rssi >= -70 {
        3
    } else if rssi >= -80 {
        2
    } else if rssi >= -90 {
        1
    } else {
        0
    }
}

fn meter_model(bars: u32) -> String {
    let bars = bars.min(5);
    (0..5).map(|i| if i < bars { '#' } else { '.' }).collect()
}

fn parse_uint_model(s: &str) -> Option<u32> {
    let mut v: u64 = 0;
    if s.is_empty() {
        return None;
    }
    for ch in s.chars() {
        if !ch.is_ascii_digit() {
            return None;
        }
        v = v * 10 + (ch as u64 - '0' as u64);
        if v > 65535 {
            return None;
        }
    }
    Some(v as u32)
}

// ---- framing state machine model (mirrors the extracted DUT) ----

const RXMAX: usize = 1 + 64 * (3 + 32);

struct Card {
    rxq: std::collections::VecDeque<u8>,
    tx_ready: bool,
    sync_stuck: bool,
    version_low: bool,
    sync: u8,
    txbuf: Vec<u8>,
    tx_frames: u32,
    tx_lo: u8,
    tx_hi: u8,
    tx_plen: u32,
    tx_pfnv: u32,
    resp: Vec<u8>,
    resp_done: bool,
    clean: bool,
    wait_rounds: u32,
    reply: Vec<u8>,
    reply_len: u32,
    reply_op: u8,
    card_code: u8,
    skipped: u8,
}

impl Card {
    fn new() -> Self {
        Card {
            rxq: std::collections::VecDeque::new(),
            tx_ready: true,
            sync_stuck: false,
            version_low: false,
            sync: 0,
            txbuf: Vec::new(),
            tx_frames: 0,
            tx_lo: 0,
            tx_hi: 0,
            tx_plen: 0,
            tx_pfnv: 0,
            resp: Vec::new(),
            resp_done: false,
            clean: false,
            wait_rounds: 2,
            reply: vec![0u8; RXMAX],
            reply_len: 0,
            reply_op: 0,
            card_code: 0,
            skipped: 0,
        }
    }

    fn reset(&mut self, flags: u8, pre: &[u8]) {
        self.rxq.clear();
        for &b in pre {
            self.push_rx(b);
        }
        self.tx_ready = flags & F_TX_FULL == 0;
        self.sync_stuck = flags & F_SYNC_STUCK != 0;
        self.version_low = flags & F_VERSION_LOW != 0;
        self.sync = 0;
        self.txbuf.clear();
        self.tx_frames = 0;
        self.tx_lo = 0;
        self.tx_hi = 0;
        self.tx_plen = 0;
        self.tx_pfnv = 0;
        self.resp.clear();
        self.resp_done = false;
        self.clean = false;
        self.wait_rounds = 2;
        self.reply_len = 0;
        self.reply_op = 0;
        self.card_code = 0;
        self.skipped = 0;
    }

    fn push_rx(&mut self, b: u8) {
        if self.rxq.len() < 16383 {
            self.rxq.push_back(b);
        }
    }

    fn rd(&mut self, reg: u8) -> u8 {
        match reg {
            0 => self.rxq.pop_front().unwrap_or(0),
            1 => {
                (if self.rxq.is_empty() { 0 } else { 0x80 })
                    | (if self.tx_ready { 0x40 } else { 0 })
            }
            5 => 0xA2,
            6 => {
                if self.version_low {
                    3
                } else {
                    5
                }
            }
            10 => self.sync,
            _ => 0,
        }
    }

    fn wr_data(&mut self, v: u8) {
        if self.txbuf.len() < 8192 {
            self.txbuf.push(v);
        }
        if self.txbuf.len() >= 3 {
            let len = self.txbuf[1] as usize | ((self.txbuf[2] as usize) << 8);
            if self.txbuf.len() == 3 + len {
                self.tx_frames += 1;
                self.tx_lo = self.txbuf[1];
                self.tx_hi = self.txbuf[2];
                self.tx_plen = len as u32;
                self.tx_pfnv = fnv(&self.txbuf[3..3 + len]);
                if !self.resp_done {
                    for k in 0..self.resp.len() {
                        let b = self.resp[k];
                        self.push_rx(b);
                    }
                    self.resp_done = true;
                }
                self.txbuf.clear();
            }
        }
        if self.txbuf.len() >= 8192 {
            self.txbuf.clear();
        }
    }

    fn wr(&mut self, reg: u8, v: u8) {
        match reg {
            0 => self.wr_data(v),
            4 => {
                if v & 0x08 != 0 {
                    self.rxq.clear();
                    if !self.sync_stuck {
                        self.sync ^= 1;
                    }
                }
            }
            _ => {}
        }
    }

    fn wait_status(&mut self, mask: u8) -> bool {
        let mut outer = self.wait_rounds;
        loop {
            let mut n: u8 = 0;
            loop {
                if self.rd(1) & mask != 0 {
                    return true;
                }
                n = n.wrapping_sub(1);
                if n == 0 {
                    break;
                }
            }
            outer -= 1;
            if outer == 0 {
                break;
            }
        }
        false
    }

    fn read_frame(&mut self) -> bool {
        let mut h = [0u8; 3];
        for i in 0..3 {
            if !self.wait_status(0x80) {
                return false;
            }
            h[i] = self.rd(0);
        }
        self.reply_op = h[0];
        self.reply_len = h[1] as u32 | (h[2] as u32) << 8;
        let mut i = 0u32;
        while i < self.reply_len {
            if !self.wait_status(0x80) {
                return false;
            }
            let b = self.rd(0);
            if (i as usize) < RXMAX {
                self.reply[i as usize] = b;
            }
            i += 1;
        }
        true
    }

    fn flush_card(&mut self) -> bool {
        let was = self.rd(10);
        self.wr(4, 0x08);
        self.wr(4, 0x04);
        if self.rd(6) < 4 {
            return true;
        }
        let mut n: u16 = 0;
        loop {
            n = n.wrapping_sub(1);
            if n == 0 {
                break;
            }
            if self.rd(10) != was {
                return true;
            }
        }
        false
    }

    /// Returns the extraction-independent result code (0 OK, 1 NOROOM,
    /// 2 NOREPLY, 3 REFUSED, 4 NOSYNC).
    fn round_trip(&mut self, op: u8, len: u32) -> i32 {
        let mut result = 2;
        self.skipped = 0;
        if !self.clean {
            if !self.flush_card() {
                result = 4;
                self.clean = false;
                return result;
            }
            self.clean = true;
        }
        while self.rd(1) & 0x80 != 0 && self.skipped < 200 {
            if !self.read_frame() {
                self.clean = false;
                return result;
            }
            self.skipped = self.skipped.wrapping_add(1);
        }
        if !self.wait_status(0x40) {
            result = 1;
            self.clean = false;
            return result;
        }
        self.wr(0, op);
        self.wr(0, (len & 0xFF) as u8);
        self.wr(0, ((len >> 8) & 0xFF) as u8);
        for i in 0..len {
            let b = (i as u8).wrapping_mul(3).wrapping_add(1);
            self.wr(0, b);
        }
        while self.skipped < 250 {
            if !self.read_frame() {
                break;
            }
            if self.reply_op == op | 0x80 {
                result = 0;
                break;
            }
            if self.reply_op == 0x93 && self.reply_len >= 2 && self.reply.first() == Some(&0xFF) {
                self.card_code = self.reply[1];
                result = 3;
                break;
            }
            self.skipped = self.skipped.wrapping_add(1);
        }
        if result != 0 {
            self.clean = false;
        }
        result
    }
}

fn signature_for(kind: u8) -> &'static str {
    match kind {
        0 => "ccf:scan",
        1 => "ccf:join",
        2 => "ccf:hash",
        3 => "ccf:net",
        4 => "ccf:card",
        5 => "ccf:tls",
        6 => "ccf:time",
        7 => "ccf:fmt",
        8 => "ccf:secret",
        9 => "ccf:meter",
        10 => "ccf:parse",
        11 => "ccf:frame",
        _ => "ccf:other",
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct CcfRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &CcfCase, mode: CcfMut) -> Result<CcfRun, String> {
    if !pins_ok() {
        return Ok(CcfRun { passed: false, failure_signature: Some("ccf:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    let mut groups: Vec<u8> = Vec::new();
    for inp in &case.inputs {
        groups.push(inp.kind);
        match inp.kind {
            0 => {
                let (payload, max) = CCF_SCAN[inp.a as usize % CCF_SCAN.len()];
                input.push_str(&format!("S {} {}\n", max, hexs(payload)));
                match scan_model(payload, max as u32) {
                    None => expected.push("R -1".to_string()),
                    Some(nets) => {
                        let mut line = format!("R {}", nets.len());
                        for n in &nets {
                            line.push_str(&format!(" {} {} {}", n.rssi, n.auth, hexs(&n.ssid)));
                        }
                        expected.push(line);
                    }
                }
            }
            1 => {
                let (ssid, psk, cap) = ccf_join(inp.a);
                input.push_str(&format!("J {} {} {}\n", cap, hexs(&ssid), hexs(&psk)));
                match join_model(&ssid, &psk, cap) {
                    None => expected.push("R -1 -".to_string()),
                    Some(buf) => expected.push(format!("R {} {}", buf.len(), hexs(&buf))),
                }
            }
            2 => {
                let (len, cap) = CCF_HASH[inp.a as usize % CCF_HASH.len()];
                input.push_str(&format!("H {} {}\n", len, cap));
                match hash_model(len, cap) {
                    None => expected.push("R -1 - - - - -".to_string()),
                    Some((plen, buf)) => {
                        let data = &buf[3..];
                        let first = &data[..data.len().min(8)];
                        expected.push(format!(
                            "R {} {} {} {} {:08x} {}",
                            plen, plen, buf[1], buf[2], fnv(data), hexs(first)
                        ));
                    }
                }
            }
            3 => {
                let p = ccf_net(inp.a);
                input.push_str(&format!("N {}\n", hexs(&p)));
                match netinfo_model(&p) {
                    None => expected.push("R -1".to_string()),
                    Some(n) => expected.push(format!(
                        "R 0 {} {}.{}.{}.{} {}.{}.{}.{} {}.{}.{}.{} {}.{}.{}.{} {}.{}.{}.{} {:02x}:{:02x}:{:02x}:{:02x}:{:02x}:{:02x} {} {} {} {} {} {}.{}.{}.{}",
                        n.link_state,
                        n.ip[0], n.ip[1], n.ip[2], n.ip[3],
                        n.mask[0], n.mask[1], n.mask[2], n.mask[3],
                        n.gw[0], n.gw[1], n.gw[2], n.gw[3],
                        n.dns1[0], n.dns1[1], n.dns1[2], n.dns1[3],
                        n.dns2[0], n.dns2[1], n.dns2[2], n.dns2[3],
                        n.mac[0], n.mac[1], n.mac[2], n.mac[3], n.mac[4], n.mac[5],
                        n.rssi, hexs(&n.ssid), n.has_ll as u32, n.ll_active,
                        n.ll_mode, n.gs_ip[0], n.gs_ip[1], n.gs_ip[2], n.gs_ip[3]
                    )),
                }
            }
            4 => {
                let p = ccf_card(inp.a);
                input.push_str(&format!("I {}\n", hexs(&p)));
                match cardinfo_model(&p) {
                    None => expected.push("R -1".to_string()),
                    Some((serial, reset, clock)) => {
                        expected.push(format!("R 0 {} {} {}", hexs(&serial), reset, clock))
                    }
                }
            }
            5 => {
                let p = ccf_tls(inp.a);
                input.push_str(&format!("T {}\n", hexs(&p)));
                match tlsinfo_model(&p) {
                    None => expected.push("R -1".to_string()),
                    Some((valid, verified, version, cipher, cn)) => expected.push(format!(
                        "R 0 {} {} {} {} {}",
                        valid, verified, hexs(&version), hexs(&cipher), hexs(&cn)
                    )),
                }
            }
            6 => {
                let (is_time, p) = ccf_time(inp.a);
                if is_time {
                    input.push_str(&format!("E {}\n", hexs(&p)));
                    match time_model(&p) {
                        None => expected.push("R -".to_string()),
                        Some(s) => expected.push(format!("R {s}")),
                    }
                } else {
                    input.push_str(&format!("L {}\n", hexs(&p)));
                    match localtime_model(&p) {
                        None => expected.push("R -1 - -".to_string()),
                        Some((valid, auto, secs)) => {
                            expected.push(format!("R {valid} {auto} {secs}"))
                        }
                    }
                }
            }
            7 => {
                let (secs, from1904, cap) = CCF_FMT[inp.a as usize % CCF_FMT.len()];
                input.push_str(&format!("G {} {} {}\n", secs, from1904, cap));
                match format_model(secs, from1904 != 0, cap) {
                    None => expected.push("R -1 -".to_string()),
                    Some(s) => expected.push(format!("R 0 {}", hexs(s.as_bytes()))),
                }
            }
            8 => {
                let (src, cap) = CCF_SEC[inp.a as usize % CCF_SEC.len()];
                input.push_str(&format!("K {} {}\n", cap, hexs(src)));
                match secret_model(src, cap) {
                    None => expected.push("R -1 -".to_string()),
                    Some(out) => expected.push(format!("R {} {}", out.len(), hexs(&out))),
                }
            }
            9 => {
                let (rssi, auth) = CCF_METER[inp.a as usize % CCF_METER.len()];
                input.push_str(&format!("M {} {}\n", rssi, auth));
                let bars = bars_model(rssi);
                let name = if auth != 0 { "WPA2" } else { "open" };
                expected.push(format!("R {} {} {}", bars, hexs(meter_model(bars).as_bytes()), name));
            }
            10 => {
                let text = CCF_PARSE[inp.a as usize % CCF_PARSE.len()];
                let hex = if text.is_empty() { "-".to_string() } else { hexs(text.as_bytes()) };
                input.push_str(&format!("P {}\n", hex));
                match parse_uint_model(text) {
                    None => expected.push("R -1 -".to_string()),
                    Some(v) => expected.push(format!("R 0 {v}")),
                }
                input.push_str(&format!("Q {}\n", hex));
                match parse_uint_model(text) {
                    Some(v) if (1..=255).contains(&v) => expected.push(format!("R 0 {v}")),
                    _ => expected.push("R -1 -".to_string()),
                }
            }
            _ => {
                let scen = frame_scen(inp.a).ok_or_else(|| format!("bad frame scenario {}", inp.a))?;
                let mut card = Card::new();
                card.reset(scen.flags, &scen.pre);
                input.push_str(&format!("Z {} {}\n", scen.flags, hexs(&scen.pre)));
                expected.push("R 0".to_string());
                for (ci, call) in scen.calls.iter().enumerate() {
                    input.push_str(&format!("F {} {} {}\n", call.op, call.len, hexs(&call.resp)));
                    card.resp = call.resp.clone();
                    card.resp_done = false;
                    let r = card.round_trip(call.op, call.len);
                    let stored = card.reply_len.min(RXMAX as u32) as usize;
                    expected.push(format!(
                        "R {} {} {} {} {:08x} {} {} {} {} {} {} {} {:08x}",
                        r,
                        card.reply_op,
                        card.reply_len,
                        stored,
                        fnv(&card.reply[..stored]),
                        card.card_code,
                        card.skipped,
                        card.clean as u32,
                        card.tx_frames,
                        card.tx_lo,
                        card.tx_hi,
                        card.tx_plen,
                        card.tx_pfnv
                    ));
                    if ci == 0 && !scen.mid.is_empty() {
                        input.push_str(&format!("A {}\n", hexs(&scen.mid)));
                        expected.push("R 0".to_string());
                        for &b in &scen.mid {
                            card.push_rx(b);
                        }
                    }
                }
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-ccf-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(CcfRun { passed: false, failure_signature: Some("ccf:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_CCF_DEBUG").is_some() {
                eprintln!("CCF MISMATCH line {i}: expected {e:?} actual {a:?}");
            }
            let g = groups.get(i).copied().unwrap_or(11);
            failure = Some(signature_for(g).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    Ok(CcfRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_ccf(case: &CcfCase, mode: CcfMut) -> Result<CcfRun, String> {
    run_case(case, mode)
}

pub fn run_ccf_clean(case: &CcfCase, _mutate: bool) -> Result<CcfRun, String> {
    run_case(case, CcfMut::Clean)
}

pub fn ccf_witness_case() -> CcfCase {
    CcfCase { inputs: crate::case::ccf_witness_inputs() }
}

pub const CCF_MAX: usize = crate::case::CCF_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = ccf_witness_case();
        assert!(case.in_support());
        let r = run_ccf(&case, CcfMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn all_mutations_kill_on_witness() {
        let case = ccf_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in CCF_MUTATIONS {
            let r = run_ccf(&case, m).expect("run mutant");
            eprintln!("ccf mutation {} killed={} sig={:?}", m.tag(), !r.passed, r.failure_signature);
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 5, "distinct signatures: {sigs:?}");
    }

    #[test]
    fn models_cover_each_kind() {
        for a in 0..CCF_SCAN.len() {
            let (p, max) = CCF_SCAN[a];
            let _ = scan_model(p, max as u32);
        }
        for a in 0..CCF_FRAME_COUNT {
            assert!(frame_scen(a).is_some());
        }
    }
}
