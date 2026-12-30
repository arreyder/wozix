//! ROCK Slice 68 `cogs_drv_fifo` (A2-1371, ROCK-76): pin the A2-1360 A2CoGS
//! Slot 6 FIFO driver (`os/maux/direct/drv/cogs.s` @ `19b3c69a`, `4de95948…`)
//! HOST-side, against the driver's own register/frame contract
//! (`drv/cogs-abi.md`, `6e22654b…`) and its vrEmu6502 test
//! (`test/cogs_test.c`, `685cce4d…`):
//!   - slot I/O addressing: sixteen registers at `$C080 + slot*16` with
//!     absolute DATA/STATUS/RXLO(+latch)/RXHI/CONTROL/ID/VERSION/SYNC
//!     operands, patched by `patch_io` for slots 1..7;
//!   - TX/RX FIFO ready-bit polling (`$40` TX_READY, `$80` RX_AVAIL) with
//!     the frame `[op][len_lo][len_hi][payload]`, the `<= 2048` send bound,
//!     main-memory buffer bounds `$0200..$C000`, the page-at-a-time TX
//!     readiness checks, and the never-pop-an-empty-FIFO rule;
//!   - reply/event parsing: unexpected frames skipped by length, `ERROR`
//!     with socket `$FF` refused as `R_CARD` (socket/code consumed, the
//!     rest dropped), `R_TRUNC` for an over-long reply, the 255-frame
//!     event bound and the wait-budget timeout that sets `dirty`;
//!   - clean state reset: `dirty` forces a CONTROL `$08`/`$04` + SYNC
//!     resynchronize before the next FIFO operation, and the manual
//!     resynchronize operation does not by itself clear `dirty`.
//!
//! The pinned `cogs.s` is transcribed into a host C driver operated over a
//! deterministic mock card (two FIFOs, latched RXHI, TX room, SYNC) and is
//! compared byte-for-byte against independent Rust models of the register
//! map, the buffer bound and the transaction state machine. Twenty-eight
//! targeted mutations of the transcription (patch/operand, mask, byte
//! order, bounds, clamp, split, timeout, error, event-bound, resync, ping,
//! badop, absent and truncation families) must all be killed. Mutations
//! patch only temp copies.

use crate::case::{CdfCase, CDF_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::collections::VecDeque;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// `os/maux/direct/drv/cogs.s` at the pinned A2-1360 tree.
pub const CDF_SHA: &str = "4de95948ee474646a72ed9fd49d7e44e2832dfb674655808adbbf672afe879f1";
/// `os/maux/direct/test/cogs_test.c` (the A2-1360 vrEmu6502 host test).
pub const CDF_TEST_SHA: &str = "685cce4d70fc2aebb4d296f4df92ff0fd634f1c0a2f033d210862f095be352a5";
/// `os/maux/direct/drv/cogs-abi.md` (the interface contract).
pub const CDF_ABI_SHA: &str = "6e22654b4aa1e5d0b93c50231cf8b512c168e759719b24356c976f96c4ace22c";

const REL_S: &str = "os/maux/direct/drv/cogs.s";
const REL_TEST: &str = "os/maux/direct/test/cogs_test.c";
const REL_ABI: &str = "os/maux/direct/drv/cogs-abi.md";

/// Resolve the pinned A2-1360 tree (`$A2_COGS_DRV_TREE`, sibling
/// `a2-1360`, then root) by the full pin list, with git-object
/// fallback at the pinned rev so a pruned sibling worktree cannot
/// fail the slice closed (A2-1830).
pub fn cdf_tree() -> Result<PathBuf, String> {
    use crate::pin_tree::PinFile;
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_COGS_DRV_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1360"));
    }
    cands.push(root);
    let files = [
        PinFile { rel: REL_S, sha: CDF_SHA },
        PinFile { rel: REL_TEST, sha: CDF_TEST_SHA },
        PinFile { rel: REL_ABI, sha: CDF_ABI_SHA },
    ];
    crate::pin_tree::resolve_pinned_tree(&cands, "ae85af9e342b8a0542b163a9405014bc390f1f10", &files)
}

/// Fail-closed source pins against the pinned A2-1360 bytes.
pub fn cdf_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let s = String::from_utf8_lossy(&rd(REL_S)).into_owned();
    let t = String::from_utf8_lossy(&rd(REL_TEST)).into_owned();
    let a = String::from_utf8_lossy(&rd(REL_ABI)).into_owned();
    vec![
        ("cogs.s sha", crate::sha256::sha256_hex(&rd(REL_S)) == CDF_SHA),
        ("cogs_test.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == CDF_TEST_SHA),
        ("cogs-abi.md sha", crate::sha256::sha256_hex(&rd(REL_ABI)) == CDF_ABI_SHA),
        // ---- slot I/O addressing ----
        ("data read $C080", s.contains("get_data:   lda $C080")),
        ("data write $C080", s.contains("put_data:   sta $C080")),
        ("status $C081", s.contains("get_status: lda $C081")),
        ("rxlo $C082", s.contains("get_rxlo:   lda $C082")),
        ("rxhi $C083", s.contains("get_rxhi:   lda $C083")),
        ("ctrl $C084", s.contains("put_ctrl:   sta $C084")),
        ("id $C085", s.contains("get_id:     lda $C085")),
        ("ver $C086", s.contains("get_ver:    lda $C086")),
        ("sync $C08A", s.contains("get_sync:   lda $C08A")),
        ("patch base $80", s.contains("ora #$80")),
        ("patch sync +A", s.contains("adc #4\n        sta get_sync+1")),
        ("abi sixteen registers", a.contains("sixteen registers at `$C080 + slot*16`")),
        ("abi frames", a.contains("`opcode, LEN_LO, LEN_HI,\npayload` over two FIFOs") && a.contains("at most 2,048 bytes")),
        // ---- page-aligned hot loops (A2-1360) ----
        ("align send", s.contains(".align 256\nsend:")),
        ("align rx_payload", s.contains(".align 256\nrx_payload:")),
        ("abi page-align", a.contains("page-aligns the `send` and `rx_payload`")),
        ("tx_loop", s.contains("tx_loop:") && s.contains("bne tx_loop")),
        ("rx_loop", s.contains("rx_loop:") && s.contains("bne rx_loop")),
        ("unroll x8", s.matches(".repeat 8, I").count() >= 4),
        // ---- ready bits + frame order ----
        ("rx avail bit", s.contains("lda #$80                ; RX_AVAIL")),
        ("tx ready bit", s.contains("send:   pha\n        lda #$40\n        jsr wait_status")),
        ("tx frame order", s.contains("jsr put_data\n        lda txlen\n        jsr put_data\n        lda txlen+1\n        jsr put_data")),
        ("hdr order", s.contains("sta mb_rop") && s.contains("sta mb_rlen\n        jsr get_byte\n        bcs rh_out\n        sta mb_rlen+1")),
        ("rxlo latches rxhi", s.contains("av_try: jsr get_rxlo            ; reading RXLO latches RXHI")),
        // ---- bounds and length gate ----
        ("max payload $0800", s.contains("MAXPAYLOAD    = $0800")),
        ("len gate", s.contains("cmp #>MAXPAYLOAD") && s.contains("bne oc_bad")),
        ("buffer floor", s.contains("cpx #2\n        bcc bc_bad")),
        ("buffer ceiling", s.contains("cpx #$C0\n        bcs bc_bad")),
        ("buffer end", s.contains("adc blen+1\n        bcs bc_bad\n        cmp #$C0")),
        ("abi buffer range", a.contains("A buffer must lie in `$0200` to `$BFFF` inclusive")),
        // ---- error / timeout / resync ----
        ("reason codes", s.contains("R_ABSENT  = 1") && s.contains("R_SYNC    = 8")),
        ("txfull", s.contains("se_full:\n        lda #R_TXFULL")),
        ("trunc", s.contains("lda #R_TRUNC")),
        ("card refusal", s.contains("cmp #$FF                ; not tied to a socket: our command was refused")
            && s.contains("sta mb_carderr")),
        ("event bound", s.contains("cmp #255                ; a card that only ever talks about something else")),
        ("timeout dirty", s.contains("cmp #R_TIMEOUT\n        bne en_kept\n        lda #1\n        sta dirty")),
        ("resync control order", s.contains("lda #$08\n        jsr put_ctrl\n        lda #$04\n        jsr put_ctrl")),
        ("resync sync wait", s.contains("op_resync:") && s.contains("cmp sync0")),
        ("abi trickle resync", a.contains("CONTROL bit 3 (flush") && a.contains("reset the parser), bit 2")),
        ("abi event bound 254", a.contains("254 frames that were not it")),
        // ---- cogs_test.c invariants ----
        ("no empty pop", t.contains("if (!avail) { empty_pops++; return 0; }")),
        ("no $C300 read", t.contains("a >= 0xC300 && a < 0xC400")),
        ("trunc expectation", t.contains("unsigned stored = fits ? n : cap")),
        ("trunc reason", t.contains("MB(M_REASON) == (fits ? 0 : R_TRUNC)")),
        ("guard byte", t.contains("ram[RX - 1] == 0xEE")),
        ("clean stream", t.contains("rx_head == rx_tail && empty_pops == 0 && txn == 0")),
        ("byte exact", t.contains("ram[RX + i] == ram[TX + i]")),
        ("zero page untouched", t.contains("ram[0x48] == 0x91 && ram[0x49] == 0x92")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match cdf_tree() {
        Ok(t) => cdf_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- the host transcription ----------------------------------------------

const DRIVER_C: &str = r##"/* Host transcription of the A2-1360 A2CoGS FIFO driver protocol (cogs.s)
 * against a deterministic mock card built from the same register map. One
 * scenario per stdin line; stdout is the driver transcript. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define R_ABSENT 1
#define R_BADOP 2
#define R_BADBUF 3
#define R_TXFULL 4
#define R_TIMEOUT 5
#define R_TRUNC 6
#define R_CARD 7
#define R_SYNC 8

#define MAXPAYLOAD 0x800
#define RQBUF 8192
#define TXBUF (3 + MAXPAYLOAD)
#define RXBUF 4096

/* ---- mock card ---- */
static int card_slot = -1;
static uint8_t rxq[RQBUF];
static unsigned rx_head, rx_tail, rx_lat;
static int tx_cap;                    /* accepted before TX_READY drops; 255 = never */
static unsigned tx_written, txn;
static uint8_t txf[TXBUF];
static int ghost;                     /* STATUS ready while RXLO/RXHI read 0 */
static int sync_dead;
static unsigned sync_val;
static unsigned polls, pops, pushes, empty_pops, ctrl_writes;
static unsigned sc_events, sc_reply_op, sc_reply_len, sc_ping;
static unsigned stored_len;
static uint32_t stored_hash;

static uint8_t pat(unsigned i) { return (uint8_t)(i * 31u + 7u); }
static void q_push(uint8_t b) { rxq[rx_tail++ & (RQBUF - 1u)] = b; }
static unsigned q_len(void) { return rx_tail - rx_head; }
static int tx_ready(void) { return tx_cap >= 255 || (int)tx_written < tx_cap; }

static void push_frame(unsigned op, unsigned n, const uint8_t *p) {
    q_push((uint8_t)op); q_push((uint8_t)(n & 0xff)); q_push((uint8_t)(n >> 8));
    for (unsigned i = 0; i < n; i++) q_push(p ? p[i] : pat(i));
}

static void card_dispatch(void) {
    static const uint8_t ev1[] = {2};
    static const uint8_t ev2[] = {2, 9, 0};
    static const uint8_t ev3[] = {0xFF, 11, 4, 'n', 'o', 'p', 'e'};
    static const uint8_t fw[] = {1, 36, 4, 0xFF};
    if (sc_ping) { push_frame(0x80, 4, fw); return; }
    switch (sc_events) {
    case 1: push_frame(0x94, 1, ev1); break;
    case 2: push_frame(0x93, 3, ev2); break;
    case 3: push_frame(0x93, 7, ev3); break;
    case 4: push_frame(0x96, 1500, 0); break;
    case 5: for (int i = 0; i < 255; i++) push_frame(0x94, 1, ev1); break;
    default: break;
    }
    if (sc_reply_op) push_frame((uint8_t)sc_reply_op, sc_reply_len, 0);
}

static uint8_t card_read(unsigned reg) {
    unsigned avail;
    switch (reg) {
    case 0:
        if (!q_len()) { empty_pops++; return 0; }
        pops++;
        return rxq[rx_head++ & (RQBUF - 1u)];
    case 1:
        polls++;
        return (uint8_t)(((ghost || q_len()) ? 0x80 : 0) | (tx_ready() ? 0x40 : 0) | 0x10);
    case 2:
        avail = ghost ? 0 : q_len();
        rx_lat = avail >> 8;
        return (uint8_t)avail;
    case 3:
        return (uint8_t)rx_lat;
    case 5: return 0xA2;
    case 6: return 4;
    case 0xA: return (uint8_t)sync_val;
    default: return 0;
    }
}

static void card_write(unsigned reg, uint8_t v) {
    if (reg == 0) {
        pushes++;
        if (!tx_ready()) return;
        tx_written++;
        if (txn < TXBUF) txf[txn++] = v;
        if (txn >= 3 && txn == 3u + ((unsigned)txf[1] | (unsigned)txf[2] << 8)) {
            card_dispatch();
            txn = 0;
        }
    } else if (reg == 4) {
        ctrl_writes++;
        if (v & 8) { txn = 0; if (!sync_dead) sync_val++; }
        if (v & 4) { rx_head = rx_tail; }
    }
}

/* ---- absolute slot I/O: the driver computes the address, the card decodes it ---- */
static unsigned drv_slot = 6;
#define IO(off) (uint16_t)(0xC080u + drv_slot * 16u + (off))
static uint16_t io_data(void) { return IO(0); }
static uint16_t io_status(void) { return IO(1); }
static uint16_t io_rxlo(void) { return IO(2); }
static uint16_t io_rxhi(void) { return IO(3); }
static uint16_t io_ctrl(void) { return IO(4); }
static uint16_t io_sync(void) { return IO(10); }

static uint8_t drv_read(uint16_t addr) {
    unsigned slot = (addr - 0xC080u) >> 4, reg = addr & 15u;
    if ((int)slot != card_slot) return 0;
    return card_read(reg);
}
static void drv_write(uint16_t addr, uint8_t v) {
    unsigned slot = (addr - 0xC080u) >> 4, reg = addr & 15u;
    if ((int)slot != card_slot) return;
    card_write(reg, v);
}

/* ---- wait budget: units of 65,536 polls ---- */
static unsigned mb_budget = 1;
static uint8_t wait0, wait1, wait2;
static void budget_reset(void) { wait0 = wait1 = 0; wait2 = (uint8_t)(mb_budget ? mb_budget : 1); }
static int tick1(void) {
    if (--wait0) return 0;
    if (--wait1) return 0;
    if (--wait2) return 0;
    return 1;
}
static int wait_status(uint8_t mask) {
    uint8_t st = drv_read(io_status());
    if (st & mask) return 0;
    budget_reset();
    for (;;) {
        st = drv_read(io_status());
        if (st & mask) return 0;
        if (tick1()) return 1;
    }
}

/* ---- driver state ---- */
static unsigned txlen, rxcap, mb_rlen, mb_events;
static uint16_t mb_rop;
static uint8_t reason, dirty, mb_slot, mb_carderr, last_rc, last_err;
static uint8_t rxb[RXBUF];

static int present_ok(void) {
    if (!mb_slot) { reason = R_ABSENT; return 0; }           /* cdf-present */
    return 1;
}

static int send_frame(uint8_t op, unsigned len) {
    if (wait_status(0x40)) {                     /* cdf-tx-frame-mask */
        reason = R_TXFULL;                       /* cdf-txfull-reason */
        return 1;
    }
    drv_write(io_data(), op);
    drv_write(io_data(), (uint8_t)(len & 0xff));
    drv_write(io_data(), (uint8_t)(len >> 8));   /* cdf-len-order */
    if (!len) return 0;
    unsigned pages = len >> 8;
    while (pages--) {
        if (wait_status(0x40)) {                 /* cdf-tx-page-mask */
            reason = R_TXFULL;
            return 1;
        }
        for (unsigned i = 0; i < 256; i++) drv_write(io_data(), pat(i));
    }
    unsigned rest = len & 0xff;
    for (unsigned i = 0; i < rest; i++) drv_write(io_data(), pat(i));
    return 0;
}

static int get_byte(uint8_t *out) {
    if (wait_status(0x80)) {                     /* cdf-rx-mask */
        reason = R_TIMEOUT;
        return 1;
    }
    *out = drv_read(io_data());
    return 0;
}

static int read_header(void) {
    uint8_t b;
    if (get_byte(&b)) return 1;
    mb_rop = b;
    if (get_byte(&b)) return 1;
    mb_rlen = b;                                 /* cdf-hdr-lo */
    if (get_byte(&b)) return 1;
    mb_rlen |= (unsigned)b << 8;                 /* cdf-hdr-hi */
    return 0;
}

static unsigned avail_count;
static int available(unsigned want) {
    uint8_t tries = 0; /* the asm's byte counter wraps at 256 */
    for (;;) {
        unsigned lo = drv_read(io_rxlo());       /* cdf-avail-latch */
        unsigned hi = drv_read(io_rxhi());
        unsigned count = (hi << 8) | lo;
        if (count) {
            if (count > want) count = want;      /* cdf-avail-clamp */
            avail_count = count;
            return 0;
        }
        if (++tries == 0) { reason = R_TIMEOUT; return 1; }
        if (wait_status(0x80)) { reason = R_TIMEOUT; return 1; }
    }
}

static int discard(unsigned want) {
    while (want) {
        if (available(want)) return 1;
        unsigned c = avail_count;
        while (c--) drv_read(io_data());
        want -= avail_count;
    }
    return 0;
}

static int rx_payload(void) {
    unsigned want = mb_rlen, rest = 0;
    if (want > rxcap) { rest = want - rxcap; want = rxcap; }   /* cdf-split-min */
    while (want) {
        if (available(want)) return 1;
        unsigned c = avail_count;
        while (c--) {
            uint8_t b = drv_read(io_data());
            if (stored_len < RXBUF) rxb[stored_len] = b;
            stored_len++;
            stored_hash = (stored_hash ^ b) * 16777619u;
        }
        want -= avail_count;
    }
    return discard(rest);
}

static int transact(uint8_t op, uint8_t exp) {
    uint8_t b;
    mb_events = 0; mb_rop = 0; mb_rlen = 0; mb_carderr = 0;
    if (send_frame(op, txlen)) return 1;
    for (;;) {
        if (read_header()) return 1;
        if ((uint8_t)mb_rop == exp) {
            if (rx_payload()) return 1;
            if (rxcap < mb_rlen) { reason = R_TRUNC; return 1; }   /* cdf-trunc */
            return 0;
        }
        if ((uint8_t)mb_rop == 0x93 && mb_rlen >= 2) {             /* cdf-err-min2 */
            unsigned sock, code;
            if (get_byte(&b)) return 1;
            sock = b;
            if (get_byte(&b)) return 1;
            code = b;
            mb_rlen -= 2;                                          /* cdf-err-minus2 */
            if (discard(mb_rlen)) return 1;
            if (sock != 0xFF) goto counted;                        /* cdf-err-ff */
            mb_carderr = (uint8_t)code;
            reason = R_CARD;
            return 1;
        }
        if (discard(mb_rlen)) return 1;
counted:
        if (++mb_events == 255) {                                  /* cdf-event-bound */
            reason = R_TIMEOUT;
            return 1;
        }
    }
}

static int op_poll(void) {
    mb_rop = 0; mb_rlen = 0;
    if (drv_read(io_status()) & 0x80) {          /* cdf-poll-ready */
        if (read_header()) return 1;
        if (rx_payload()) return 1;
        if (rxcap < mb_rlen) { reason = R_TRUNC; return 1; }
    }
    return 0;
}

static int op_resync(void) {
    unsigned s0 = drv_read(io_sync());
    drv_write(io_ctrl(), 0x08);                  /* cdf-resync-a */
    drv_write(io_ctrl(), 0x04);                  /* cdf-resync-b */
    budget_reset();
    for (;;) {
        if (drv_read(io_sync()) != s0) return 0; /* cdf-sync-change */
        if (tick1()) { reason = R_SYNC; return 1; }   /* cdf-sync-reason */
    }
}

static int dirty_gate(void) {
    if (dirty) {
        if (op_resync()) return 1;
        dirty = 0;                               /* cdf-dirty-clear */
    }
    return 0;
}

static int entry_op(uint8_t op) {
    reason = 0;
    if (!present_ok()) return 1;
    if (op >= 5) { reason = R_BADOP; return 1; }             /* cdf-badop */
    if (op < 3) { if (dirty_gate()) return 1; }
    switch (op) {
    case 0:
        txlen = 0; rxcap = 4; sc_ping = 1; sc_reply_op = 0x80; sc_reply_len = 4;
        return transact(0, 0x80);                            /* cdf-ping-expect */
    case 1:
        txlen = 0; rxcap = 0; sc_ping = 0; sc_reply_op = 0x81; sc_reply_len = 0;
        return transact(1, 0x81);
    case 2: return op_poll();
    case 3: return op_resync();
    default: (void)drv_read(io_status()); return 0;
    }
}

static int bufcheck(unsigned ptr, unsigned len) {
    unsigned hi = (ptr >> 8) & 0xff, carry, end_hi, end_lo;
    if (hi < 2) return 0;                        /* cdf-bound-low */
    if (hi >= 0xC0) return 0;                    /* cdf-bound-high */
    end_lo = (ptr & 0xff) + (len & 0xff);
    carry = end_lo >> 8;
    end_lo &= 0xff;
    end_hi = hi + ((len >> 8) & 0xff) + carry;
    if (end_hi > 0xff) return 0;                 /* cdf-bound-carry */
    if (end_hi > 0xC0 || (end_hi == 0xC0 && end_lo != 0)) return 0;
    return 1;
}

static int len_gate(unsigned len) {
    if (len > MAXPAYLOAD) return 0;              /* cdf-len-gate */
    return 1;
}

/* ---- per-line reset and scenarios ---- */
static void reset_all(void) {
    rx_head = rx_tail = rx_lat = 0;
    tx_written = txn = 0;
    polls = pops = pushes = empty_pops = ctrl_writes = 0;
    sync_val = 0; stored_len = 0; stored_hash = 0x811c9dc5u;
    reason = dirty = mb_slot = mb_carderr = 0;
    mb_rlen = 0; mb_rop = 0; mb_events = 0;
    txlen = rxcap = 0; tx_cap = 255; ghost = 0; sync_dead = 0;
    sc_events = sc_reply_op = sc_reply_len = sc_ping = 0;
    mb_budget = 1; last_rc = 0; last_err = 0;
}

static void run_t(unsigned present, unsigned dirty0, unsigned op, unsigned expect_raw,
                  unsigned len, unsigned cap, unsigned events, unsigned reply_op,
                  unsigned reply_len, unsigned budget, unsigned ghostv, unsigned capv) {
    reset_all();
    mb_slot = (uint8_t)(present ? 6 : 0);
    card_slot = present ? 6 : -1;
    drv_slot = 6;
    dirty = (uint8_t)dirty0;
    mb_budget = budget;
    ghost = (int)ghostv;
    tx_cap = (int)cap;
    sc_events = events; sc_reply_op = reply_op; sc_reply_len = reply_len; sc_ping = 0;
    txlen = len; rxcap = capv;
    reason = 0;
    if (!present_ok()) { last_rc = 1; }
    else if (dirty_gate()) { last_rc = 1; }
    else {
        uint8_t exp = (uint8_t)(expect_raw ? expect_raw : ((op & 0xff) | 0x80));
        last_rc = (uint8_t)transact((uint8_t)op, exp);
    }
    if (reason == R_TIMEOUT) dirty = 1;          /* cdf-timeout-dirty */
    last_err = last_rc;
}

static void run_e(unsigned present, unsigned dirty0, unsigned op, unsigned budget, unsigned sync_dead_v) {
    reset_all();
    mb_slot = (uint8_t)(present ? 6 : 0);
    card_slot = present ? 6 : -1;
    drv_slot = 6;
    dirty = (uint8_t)dirty0;
    mb_budget = budget;
    sync_dead = (int)sync_dead_v;
    tx_cap = 255;
    last_rc = (uint8_t)entry_op((uint8_t)op);
    last_err = last_rc;
}

static void print_tx(char kind) {
    printf("R %c %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n",
           kind, last_rc, (unsigned)reason, (unsigned)last_err, (unsigned)mb_rop,
           mb_rlen, mb_events, (unsigned)mb_carderr, stored_len, stored_hash,
           pops, pushes, empty_pops, ctrl_writes, (unsigned)dirty, polls);
}

int main(void) {
    char line[512];
    while (fgets(line, sizeof line, stdin)) {
        char k = 0;
        if (sscanf(line, " %c", &k) != 1) continue;
        if (k == 'P') {
            unsigned slot = 6;
            reset_all();
            sscanf(line, " %*c %u", &slot);
            drv_slot = slot;
            printf("R P %04X %04X %04X %04X %04X %04X %04X %04X\n",
                   io_data(), io_status(), io_rxlo(), io_rxhi(),
                   io_ctrl(), IO(5), IO(6), io_sync());
            fflush(stdout);
            continue;
        }
        if (k == 'B') {
            unsigned ptr = 0, len = 0;
            reset_all();
            sscanf(line, " %*c %u %u", &ptr, &len);
            printf("R B %d\n", bufcheck(ptr, len));
            fflush(stdout);
            continue;
        }
        if (k == 'L') {
            unsigned len = 0;
            reset_all();
            sscanf(line, " %*c %u", &len);
            printf("R L %d %u\n", len_gate(len), len_gate(len) ? 0u : (unsigned)R_BADBUF);
            fflush(stdout);
            continue;
        }
        if (k == 'E') {
            unsigned present = 0, dirty0 = 0, op = 0, budget = 1, sd = 0;
            reset_all();
            sscanf(line, " %*c %u %u %u %u %u", &present, &dirty0, &op, &budget, &sd);
            run_e(present, dirty0, op, budget, sd);
            print_tx('E');
            fflush(stdout);
            continue;
        }
        if (k == 'T') {
            unsigned p0 = 0, p1 = 0, p2 = 0, p3 = 0, p4 = 0, p5 = 0, p6 = 0, p7 = 0, p8 = 0, p9 = 0;
            unsigned events, ghostv, budget, capv;
            reset_all();
            if (sscanf(line, " %*c %u %u %u %u %u %u %u %u %u %u",
                       &p0, &p1, &p2, &p3, &p4, &p5, &p6, &p7, &p8, &p9) != 10) continue;
            events = p6 & 7u; ghostv = (p6 >> 7) & 1u;
            budget = p9 & 0xffu; capv = p9 >> 8;
            run_t(p0, p1, p2, p3, p4, p5, events, p7, p8, budget, ghostv, capv);
            print_tx('T');
            fflush(stdout);
            continue;
        }
    }
    return 0;
}
"##;

fn patch1(src: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = src.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(src.replace(needle, repl))
}

// ---- mutations ----

/// Targeted mutations of the host transcription; every one must be killed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CdfMut {
    Clean,
    PioBaseLow,
    PioSyncOff,
    TxFrameMask,
    TxPageMask,
    RxWaitMask,
    LenHiLoSwap,
    HeaderLenLoHi,
    BoundLow0100,
    BoundHighC100,
    BoundCarryOff,
    LenGate2049,
    SplitStoreMax,
    SplitNoDrop,
    AvailNoClamp,
    AvailHiFirst,
    TimeoutKeepsClean,
    TxFullAsTimeout,
    ErrorFfAsEvent,
    ErrorRlenKeeps,
    EventBound254,
    ResyncCtrlMissing,
    ResyncNoClear,
    ResyncDeadAccept,
    PingExpectC0,
    BadopAccepts5,
    AbsentIgnored,
    TruncMissed,
    StatusAlwaysReady,
}

pub const CDF_MUTATIONS: [CdfMut; 28] = [
    CdfMut::PioBaseLow,
    CdfMut::PioSyncOff,
    CdfMut::TxFrameMask,
    CdfMut::TxPageMask,
    CdfMut::RxWaitMask,
    CdfMut::LenHiLoSwap,
    CdfMut::HeaderLenLoHi,
    CdfMut::BoundLow0100,
    CdfMut::BoundHighC100,
    CdfMut::BoundCarryOff,
    CdfMut::LenGate2049,
    CdfMut::SplitStoreMax,
    CdfMut::SplitNoDrop,
    CdfMut::AvailNoClamp,
    CdfMut::AvailHiFirst,
    CdfMut::TimeoutKeepsClean,
    CdfMut::TxFullAsTimeout,
    CdfMut::ErrorFfAsEvent,
    CdfMut::ErrorRlenKeeps,
    CdfMut::EventBound254,
    CdfMut::ResyncCtrlMissing,
    CdfMut::ResyncNoClear,
    CdfMut::ResyncDeadAccept,
    CdfMut::PingExpectC0,
    CdfMut::BadopAccepts5,
    CdfMut::AbsentIgnored,
    CdfMut::TruncMissed,
    CdfMut::StatusAlwaysReady,
];

impl CdfMut {
    fn tag(self) -> &'static str {
        match self {
            CdfMut::Clean => "clean",
            CdfMut::PioBaseLow => "pio-base",
            CdfMut::PioSyncOff => "pio-sync",
            CdfMut::TxFrameMask => "tx-frame-mask",
            CdfMut::TxPageMask => "tx-page-mask",
            CdfMut::RxWaitMask => "rx-mask",
            CdfMut::LenHiLoSwap => "len-hilo",
            CdfMut::HeaderLenLoHi => "hdr-len",
            CdfMut::BoundLow0100 => "bound-low",
            CdfMut::BoundHighC100 => "bound-high",
            CdfMut::BoundCarryOff => "bound-carry",
            CdfMut::LenGate2049 => "len-gate",
            CdfMut::SplitStoreMax => "split-max",
            CdfMut::SplitNoDrop => "split-drop",
            CdfMut::AvailNoClamp => "avail-clamp",
            CdfMut::AvailHiFirst => "avail-latch",
            CdfMut::TimeoutKeepsClean => "timeout-dirty",
            CdfMut::TxFullAsTimeout => "txfull-reason",
            CdfMut::ErrorFfAsEvent => "err-ff",
            CdfMut::ErrorRlenKeeps => "err-minus",
            CdfMut::EventBound254 => "event-bound",
            CdfMut::ResyncCtrlMissing => "resync-ctrl",
            CdfMut::ResyncNoClear => "resync-clear",
            CdfMut::ResyncDeadAccept => "resync-dead",
            CdfMut::PingExpectC0 => "ping-expect",
            CdfMut::BadopAccepts5 => "badop",
            CdfMut::AbsentIgnored => "absent",
            CdfMut::TruncMissed => "trunc",
            CdfMut::StatusAlwaysReady => "poll-ready",
        }
    }
    fn index(self) -> usize {
        match self {
            CdfMut::Clean => 0,
            CdfMut::PioBaseLow => 1,
            CdfMut::PioSyncOff => 2,
            CdfMut::TxFrameMask => 3,
            CdfMut::TxPageMask => 4,
            CdfMut::RxWaitMask => 5,
            CdfMut::LenHiLoSwap => 6,
            CdfMut::HeaderLenLoHi => 7,
            CdfMut::BoundLow0100 => 8,
            CdfMut::BoundHighC100 => 9,
            CdfMut::BoundCarryOff => 10,
            CdfMut::LenGate2049 => 11,
            CdfMut::SplitStoreMax => 12,
            CdfMut::SplitNoDrop => 13,
            CdfMut::AvailNoClamp => 14,
            CdfMut::AvailHiFirst => 15,
            CdfMut::TimeoutKeepsClean => 16,
            CdfMut::TxFullAsTimeout => 17,
            CdfMut::ErrorFfAsEvent => 18,
            CdfMut::ErrorRlenKeeps => 19,
            CdfMut::EventBound254 => 20,
            CdfMut::ResyncCtrlMissing => 21,
            CdfMut::ResyncNoClear => 22,
            CdfMut::ResyncDeadAccept => 23,
            CdfMut::PingExpectC0 => 24,
            CdfMut::BadopAccepts5 => 25,
            CdfMut::AbsentIgnored => 26,
            CdfMut::TruncMissed => 27,
            CdfMut::StatusAlwaysReady => 28,
        }
    }
}

const MUT_SLOTS: usize = 29;

fn patched_driver(mode: CdfMut) -> Result<String, String> {
    let mut src = DRIVER_C.to_string();
    match mode {
        CdfMut::Clean => {}
        CdfMut::PioBaseLow => {
            src = patch1(&src, "0xC080u + drv_slot * 16u", "0xC000u + drv_slot * 16u /* A2-1371 mutation */", "PioBaseLow")?
        }
        CdfMut::PioSyncOff => {
            src = patch1(&src, "return IO(10);", "return IO(8); /* A2-1371 mutation */", "PioSyncOff")?
        }
        CdfMut::TxFrameMask => {
            src = patch1(&src, "if (wait_status(0x40)) {                     /* cdf-tx-frame-mask */",
                "if (wait_status(0x80)) { /* A2-1371 mutation */", "TxFrameMask")?
        }
        CdfMut::TxPageMask => {
            src = patch1(&src, "if (wait_status(0x40)) {                 /* cdf-tx-page-mask */",
                "if (wait_status(0x80)) { /* A2-1371 mutation */", "TxPageMask")?
        }
        CdfMut::RxWaitMask => {
            src = patch1(&src, "if (wait_status(0x80)) {                     /* cdf-rx-mask */",
                "if (wait_status(0x40)) { /* A2-1371 mutation */", "RxWaitMask")?
        }
        CdfMut::LenHiLoSwap => {
            src = patch1(&src,
                "    drv_write(io_data(), (uint8_t)(len & 0xff));\n    drv_write(io_data(), (uint8_t)(len >> 8));   /* cdf-len-order */",
                "    drv_write(io_data(), (uint8_t)(len >> 8));   /* A2-1371 mutation */\n    drv_write(io_data(), (uint8_t)(len & 0xff));",
                "LenHiLoSwap")?
        }
        CdfMut::HeaderLenLoHi => {
            src = patch1(&src,
                "    mb_rlen = b;                                 /* cdf-hdr-lo */\n    if (get_byte(&b)) return 1;\n    mb_rlen |= (unsigned)b << 8;                 /* cdf-hdr-hi */",
                "    mb_rlen = (unsigned)b << 8;                  /* A2-1371 mutation */\n    if (get_byte(&b)) return 1;\n    mb_rlen |= b;",
                "HeaderLenLoHi")?
        }
        CdfMut::BoundLow0100 => {
            src = patch1(&src, "if (hi < 2) return 0;                        /* cdf-bound-low */",
                "if (hi < 1) return 0; /* A2-1371 mutation */", "BoundLow0100")?
        }
        CdfMut::BoundHighC100 => {
            src = patch1(&src, "if (hi >= 0xC0) return 0;                    /* cdf-bound-high */",
                "if (hi >= 0xC1) return 0; /* A2-1371 mutation */", "BoundHighC100")?
        }
        CdfMut::BoundCarryOff => {
            src = patch1(&src, "if (end_hi > 0xff) return 0;                 /* cdf-bound-carry */",
                "end_hi &= 0xff; /* A2-1371 mutation */", "BoundCarryOff")?
        }
        CdfMut::LenGate2049 => {
            src = patch1(&src, "if (len > MAXPAYLOAD) return 0;              /* cdf-len-gate */",
                "if (len > MAXPAYLOAD + 1) return 0; /* A2-1371 mutation */", "LenGate2049")?
        }
        CdfMut::SplitStoreMax => {
            src = patch1(&src, "if (want > rxcap) { rest = want - rxcap; want = rxcap; }   /* cdf-split-min */",
                "if (0) { rest = want - rxcap; want = rxcap; } /* A2-1371 mutation */", "SplitStoreMax")?
        }
        CdfMut::SplitNoDrop => {
            src = patch1(&src, "rest = want - rxcap;", "rest = 0; /* A2-1371 mutation */", "SplitNoDrop")?
        }
        CdfMut::AvailNoClamp => {
            src = patch1(&src, "if (count > want) count = want;      /* cdf-avail-clamp */",
                "/* A2-1371 mutation */", "AvailNoClamp")?
        }
        CdfMut::AvailHiFirst => {
            src = patch1(&src,
                "        unsigned lo = drv_read(io_rxlo());       /* cdf-avail-latch */\n        unsigned hi = drv_read(io_rxhi());",
                "        unsigned lo = drv_read(io_rxhi()); /* A2-1371 mutation */\n        unsigned hi = drv_read(io_rxlo());",
                "AvailHiFirst")?
        }
        CdfMut::TimeoutKeepsClean => {
            src = patch1(&src, "if (reason == R_TIMEOUT) dirty = 1;          /* cdf-timeout-dirty */",
                "/* A2-1371 mutation */", "TimeoutKeepsClean")?
        }
        CdfMut::TxFullAsTimeout => {
            src = patch1(&src, "        reason = R_TXFULL;                       /* cdf-txfull-reason */",
                "        reason = R_TIMEOUT; /* A2-1371 mutation */", "TxFullAsTimeout")?
        }
        CdfMut::ErrorFfAsEvent => {
            src = patch1(&src, "if (sock != 0xFF) goto counted;                        /* cdf-err-ff */",
                "goto counted; /* A2-1371 mutation */", "ErrorFfAsEvent")?
        }
        CdfMut::ErrorRlenKeeps => {
            src = patch1(&src, "            mb_rlen -= 2;                                          /* cdf-err-minus2 */",
                "            /* A2-1371 mutation */", "ErrorRlenKeeps")?
        }
        CdfMut::EventBound254 => {
            src = patch1(&src, "if (++mb_events == 255) {                                  /* cdf-event-bound */",
                "if (++mb_events == 254) { /* A2-1371 mutation */", "EventBound254")?
        }
        CdfMut::ResyncCtrlMissing => {
            src = patch1(&src, "    drv_write(io_ctrl(), 0x04);                  /* cdf-resync-b */\n",
                "    /* A2-1371 mutation */\n", "ResyncCtrlMissing")?
        }
        CdfMut::ResyncNoClear => {
            src = patch1(&src, "        dirty = 0;                               /* cdf-dirty-clear */",
                "        /* A2-1371 mutation */", "ResyncNoClear")?
        }
        CdfMut::ResyncDeadAccept => {
            src = patch1(&src, "if (drv_read(io_sync()) != s0) return 0; /* cdf-sync-change */",
                "return 0; /* A2-1371 mutation */", "ResyncDeadAccept")?
        }
        CdfMut::PingExpectC0 => {
            src = patch1(&src, "return transact(0, 0x80);                            /* cdf-ping-expect */",
                "return transact(0, 0xC0); /* A2-1371 mutation */", "PingExpectC0")?
        }
        CdfMut::BadopAccepts5 => {
            src = patch1(&src, "if (op >= 5) { reason = R_BADOP; return 1; }             /* cdf-badop */",
                "if (op >= 6) { reason = R_BADOP; return 1; } /* A2-1371 mutation */", "BadopAccepts5")?
        }
        CdfMut::AbsentIgnored => {
            src = patch1(&src, "if (!mb_slot) { reason = R_ABSENT; return 0; }           /* cdf-present */",
                "/* A2-1371 mutation */", "AbsentIgnored")?
        }
        CdfMut::TruncMissed => {
            src = patch1(&src, "if (rxcap < mb_rlen) { reason = R_TRUNC; return 1; }   /* cdf-trunc */",
                "if (0) { reason = R_TRUNC; return 1; } /* A2-1371 mutation */", "TruncMissed")?
        }
        CdfMut::StatusAlwaysReady => {
            src = patch1(&src, "if (drv_read(io_status()) & 0x80) {          /* cdf-poll-ready */",
                "if (1) { /* A2-1371 mutation */", "StatusAlwaysReady")?
        }
    }
    Ok(src)
}

fn build_exe(mode: CdfMut) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-cdf-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let src = patched_driver(mode)?;
    std::fs::write(dir.join("driver.c"), &src).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("cdf_driver");
    let st = Command::new(&gcc)
        .args([
            "-std=gnu99",
            "-O1",
            "-Wall",
            "-Wextra",
            "-Wno-unused-parameter",
            "-Wno-unused-function",
            "-no-pie",
        ])
        .arg(dir.join("driver.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc cogs_drv_fifo ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: CdfMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; MUT_SLOTS] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust models ----------------------------------------------

const R_ABSENT: u8 = 1;
const R_BADOP: u8 = 2;
const R_BADBUF: u8 = 3;
const R_TXFULL: u8 = 4;
const R_TIMEOUT: u8 = 5;
const R_TRUNC: u8 = 6;
const R_CARD: u8 = 7;
const R_SYNC: u8 = 8;
const UNIT: u64 = 65536;

fn fnv32(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn pat(i: usize) -> u8 {
    (i as u32 * 31 + 7) as u8
}

/// Slot I/O register map: `$C080 + slot*16` plus DATA/STATUS/RXLO/RXHI/
/// CONTROL/ID/VERSION and the SYNC register at `+$A`.
pub fn m_patch(slot: u32) -> String {
    let base = 0xC080u32 + slot * 16;
    let addrs = [
        base,
        base + 1,
        base + 2,
        base + 3,
        base + 4,
        base + 5,
        base + 6,
        base + 10,
    ];
    let hex: Vec<String> = addrs.iter().map(|a| format!("{a:04X}")).collect();
    format!("R P {}", hex.join(" "))
}

/// `bufcheck`: main memory only, `$0200 <= ptr < $C000` and `ptr+len <=
/// $C000` with the carry out of the end address rejected.
pub fn m_bounds(ptr: u32, len: u32) -> String {
    let hi = (ptr >> 8) & 0xFF;
    let mut ok = true;
    if hi < 2 || hi >= 0xC0 {
        ok = false;
    }
    if ok {
        let lo = (ptr & 0xFF) + (len & 0xFF);
        let carry = lo >> 8;
        let end_hi = hi + ((len >> 8) & 0xFF) + carry;
        let end_lo = lo & 0xFF;
        if end_hi > 0xFF {
            ok = false;
        } else if end_hi > 0xC0 || (end_hi == 0xC0 && end_lo != 0) {
            ok = false;
        }
    }
    format!("R B {}", u8::from(ok))
}

/// The `op_command` length gate: at most 2,048 payload bytes to the card.
pub fn m_len(len: u32) -> String {
    let ok = len <= 2048;
    format!("R L {} {}", u8::from(ok), if ok { 0 } else { R_BADBUF })
}

#[derive(Clone, Debug, Default)]
struct Out {
    rc: u8,
    reason: u8,
    err: u8,
    rop: u16,
    rlen: u32,
    events: u32,
    carderr: u8,
    stored: Vec<u8>,
    pops: u32,
    pushes: u32,
    empty: u32,
    ctrl: u32,
    dirty: u8,
    polls: u64,
}

struct Sim {
    out: Out,
    units: u64,
    ghost: bool,
    tx_cap: u32,
    tx_written: u32,
    q: VecDeque<u8>,
    ping: bool,
    events_code: u32,
    reply_op: u8,
    reply_len: u32,
    txlen: u32,
    rxcap: u32,
    stored_ct: u32,
}

impl Sim {
    fn new(present: bool, ghost: bool, tx_cap: u32, budget: u32, dirty0: u8) -> Sim {
        let mut out = Out::default();
        out.dirty = dirty0;
        let _ = present;
        Sim {
            out,
            units: u64::from(if budget == 0 { 1 } else { budget }),
            ghost,
            tx_cap,
            tx_written: 0,
            q: VecDeque::new(),
            ping: false,
            events_code: 0,
            reply_op: 0,
            reply_len: 0,
            txlen: 0,
            rxcap: 0,
            stored_ct: 0,
        }
    }

    fn card_ready(&self) -> bool {
        self.tx_cap >= 255 || self.tx_written < self.tx_cap
    }

    fn write_byte(&mut self, _b: u8) {
        self.out.pushes += 1;
        if self.card_ready() {
            self.tx_written += 1;
        }
    }

    fn push_frame(&mut self, op: u8, payload: &[u8]) {
        let n = payload.len() as u32;
        self.q.push_back(op);
        self.q.push_back((n & 0xFF) as u8);
        self.q.push_back((n >> 8) as u8);
        for &b in payload {
            self.q.push_back(b);
        }
    }

    fn push_pattern_frame(&mut self, op: u8, n: u32) {
        self.q.push_back(op);
        self.q.push_back((n & 0xFF) as u8);
        self.q.push_back((n >> 8) as u8);
        for i in 0..n as usize {
            let b = pat(i);
            self.q.push_back(b);
        }
    }

    fn queue_frames(&mut self) {
        match self.events_code {
            1 => self.push_frame(0x94, &[2]),
            2 => self.push_frame(0x93, &[2, 9, 0]),
            3 => self.push_frame(0x93, &[0xFF, 11, 4, b'n', b'o', b'p', b'e']),
            4 => self.push_pattern_frame(0x96, 1500),
            5 => {
                for _ in 0..255 {
                    self.push_frame(0x94, &[2]);
                }
            }
            _ => {}
        }
        if self.ping {
            self.push_frame(0x80, &[1, 36, 4, 0xFF]);
        } else if self.reply_op != 0 {
            self.push_pattern_frame(self.reply_op, self.reply_len);
        }
    }

    fn send_frame(&mut self, op: u8, txlen: u32) -> bool {
        if !self.card_ready() {
            self.out.polls += 1 + self.units * UNIT;
            self.out.reason = R_TXFULL;
            return true;
        }
        self.out.polls += 1;
        self.write_byte(op);
        self.write_byte((txlen & 0xFF) as u8);
        self.write_byte((txlen >> 8) as u8);
        if txlen == 0 {
            return false;
        }
        let pages = txlen >> 8;
        for _ in 0..pages {
            if !self.card_ready() {
                self.out.polls += 1 + self.units * UNIT;
                self.out.reason = R_TXFULL;
                return true;
            }
            self.out.polls += 1;
            for _ in 0..256 {
                self.write_byte(0);
            }
        }
        for _ in 0..(txlen & 0xFF) {
            self.write_byte(0);
        }
        false
    }

    fn get_byte(&mut self) -> Option<u8> {
        if self.ghost || !self.q.is_empty() {
            self.out.polls += 1;
            if self.q.is_empty() {
                self.out.empty += 1;
                Some(0)
            } else {
                self.out.pops += 1;
                Some(self.q.pop_front().unwrap())
            }
        } else {
            self.out.polls += 1 + self.units * UNIT;
            self.out.reason = R_TIMEOUT;
            None
        }
    }

    fn read_header(&mut self) -> Result<(), ()> {
        self.out.rop = match self.get_byte() {
            Some(b) => b as u16,
            None => return Err(()),
        };
        self.out.rlen = match self.get_byte() {
            Some(b) => b as u32,
            None => return Err(()),
        };
        let hi = match self.get_byte() {
            Some(b) => b,
            None => return Err(()),
        };
        self.out.rlen |= (hi as u32) << 8;
        Ok(())
    }

    fn available(&mut self, want: u32) -> Result<u32, ()> {
        // The asm keeps `tries` as a byte, so the retry loop gives up after
        // 256 zero-count reads, not at any host-width limit.
        let mut tries: u8 = 0;
        loop {
            let count = if self.ghost { 0 } else { self.q.len() as u32 };
            if count > 0 {
                return Ok(count.min(want));
            }
            tries = tries.wrapping_add(1);
            if tries == 0 {
                self.out.reason = R_TIMEOUT;
                return Err(());
            }
            if self.ghost {
                self.out.polls += 1;
                continue;
            }
            self.out.polls += 1 + self.units * UNIT;
            self.out.reason = R_TIMEOUT;
            return Err(());
        }
    }

    fn discard(&mut self, mut want: u32) -> bool {
        while want > 0 {
            match self.available(want) {
                Ok(c) => {
                    self.out.pops += c;
                    self.q.drain(..c as usize);
                    want -= c;
                }
                Err(()) => return true,
            }
        }
        false
    }

    fn rx_payload(&mut self) -> bool {
        let mut want = self.out.rlen.min(self.rxcap);
        let rest = self.out.rlen - want;
        while want > 0 {
            match self.available(want) {
                Ok(c) => {
                    self.out.pops += c;
                    self.q.drain(..c as usize);
                    self.stored_ct += c;
                    want -= c;
                }
                Err(()) => return true,
            }
        }
        self.discard(rest)
    }

    fn transact(&mut self, op: u8, expect: u8) -> u8 {
        self.out.events = 0;
        self.out.rop = 0;
        self.out.rlen = 0;
        self.out.carderr = 0;
        if self.send_frame(op, self.txlen) {
            return 1;
        }
        if self.tx_written == 3 + self.txlen {
            self.queue_frames();
        }
        loop {
            if self.read_header().is_err() {
                return 1;
            }
            if self.out.rop as u8 == expect {
                if self.rx_payload() {
                    return 1;
                }
                if self.out.rlen > self.rxcap {
                    self.out.reason = R_TRUNC;
                    return 1;
                }
                return 0;
            }
            if self.out.rop as u8 == 0x93 && self.out.rlen >= 2 {
                let sock = match self.get_byte() {
                    Some(b) => b,
                    None => return 1,
                };
                let code = match self.get_byte() {
                    Some(b) => b,
                    None => return 1,
                };
                self.out.rlen -= 2;
                if self.discard(self.out.rlen) {
                    return 1;
                }
                if sock != 0xFF {
                    self.out.events += 1;
                    if self.out.events == 255 {
                        self.out.reason = R_TIMEOUT;
                        return 1;
                    }
                    continue;
                }
                self.out.carderr = code;
                self.out.reason = R_CARD;
                return 1;
            }
            if self.discard(self.out.rlen) {
                return 1;
            }
            self.out.events += 1;
            if self.out.events == 255 {
                self.out.reason = R_TIMEOUT;
                return 1;
            }
        }
    }

    fn resync(&mut self, sync_dead: bool) -> bool {
        self.out.ctrl += 2;
        if sync_dead {
            self.out.reason = R_SYNC;
            return true;
        }
        false
    }

    fn op_poll(&mut self) -> u8 {
        self.out.rop = 0;
        self.out.rlen = 0;
        self.out.polls += 1;
        let ready = self.ghost || !self.q.is_empty();
        if !ready {
            return 0;
        }
        if self.read_header().is_err() {
            return 1;
        }
        if self.rx_payload() {
            return 1;
        }
        if self.out.rlen > self.rxcap {
            self.out.reason = R_TRUNC;
            return 1;
        }
        0
    }

    fn finish(&mut self, rc: u8) {
        if self.out.reason == R_TIMEOUT {
            self.out.dirty = 1;
        }
        self.out.rc = rc;
        self.out.err = rc;
        let n = self.stored_ct as usize;
        self.out.stored = if self.ping {
            vec![1, 36, 4, 0xFF][..n.min(4)].to_vec()
        } else {
            (0..n).map(pat).collect()
        };
    }
}

fn line_tx(kind: char, o: &Out) -> String {
    format!(
        "R {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}",
        kind, o.rc, o.reason, o.err, o.rop, o.rlen, o.events, o.carderr,
        o.stored.len(),
        fnv32(&o.stored),
        o.pops,
        o.pushes,
        o.empty,
        o.ctrl,
        o.dirty,
        o.polls
    )
}

/// Model one `E` (entry dispatch) scenario.
pub fn m_entry(present: u32, dirty0: u32, op: u32, budget: u32, sync_dead: u32) -> String {
    let mut s = Sim::new(present != 0, false, 255, budget, dirty0 as u8);
    if present == 0 {
        s.out.reason = R_ABSENT;
        s.finish(1);
        return line_tx('E', &s.out);
    }
    if op >= 5 {
        s.out.reason = R_BADOP;
        s.finish(1);
        return line_tx('E', &s.out);
    }
    if op < 3 && s.out.dirty != 0 {
        if s.resync(sync_dead != 0) {
            s.finish(1);
            return line_tx('E', &s.out);
        }
        s.out.dirty = 0;
    }
    let rc = match op {
        0 => {
            s.txlen = 0;
            s.rxcap = 4;
            s.ping = true;
            s.transact(0, 0x80)
        }
        1 => {
            s.txlen = 0;
            s.rxcap = 0;
            s.reply_op = 0x81;
            s.transact(1, 0x81)
        }
        2 => s.op_poll(),
        3 => u8::from(s.resync(sync_dead != 0)),
        _ => {
            s.out.polls += 1;
            0
        }
    };
    s.finish(rc);
    line_tx('E', &s.out)
}

/// Model one `T` (transact) scenario: `present dirty op expect txlen
/// txfull_after events reply_op reply_len` plus budget/ghost/rxcap.
pub fn m_transact(
    present: u32,
    dirty0: u32,
    op: u32,
    expect_raw: u32,
    txlen: u32,
    txfull_after: u32,
    events: u32,
    reply_op: u32,
    reply_len: u32,
    budget: u32,
    ghost: u32,
    rxcap: u32,
) -> String {
    let mut s = Sim::new(present != 0, ghost != 0, txfull_after, budget, dirty0 as u8);
    s.events_code = events;
    s.reply_op = reply_op as u8;
    s.reply_len = reply_len;
    if present == 0 {
        s.out.reason = R_ABSENT;
        s.finish(1);
        return line_tx('T', &s.out);
    }
    if s.out.dirty != 0 {
        if s.resync(false) {
            s.finish(1);
            return line_tx('T', &s.out);
        }
        s.out.dirty = 0;
    }
    s.txlen = txlen;
    s.rxcap = rxcap;
    let exp = if expect_raw != 0 {
        expect_raw as u8
    } else {
        (op & 0xFF) as u8 | 0x80
    };
    let rc = s.transact(op as u8, exp);
    s.finish(rc);
    line_tx('T', &s.out)
}

// ---- per-case run ----

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct CdfRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn cdf_expected(inp: &crate::case::CdfInput) -> String {
    match inp.kind {
        0 => m_patch(inp.p0),
        1 => m_bounds(inp.p0, inp.p1),
        2 => m_len(inp.p0),
        3 => m_entry(inp.p0, inp.p1, inp.p2, inp.p3, inp.p4),
        _ => {
            let events = inp.p6 & 7;
            let ghost = (inp.p6 >> 7) & 1;
            let budget = inp.p9 & 0xFF;
            let rxcap = inp.p9 >> 8;
            m_transact(
                inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, events, inp.p7, inp.p8, budget, ghost,
                rxcap,
            )
        }
    }
}

fn cdf_input_line(inp: &crate::case::CdfInput) -> String {
    match inp.kind {
        0 => format!("P {}", inp.p0),
        1 => format!("B {} {}", inp.p0, inp.p1),
        2 => format!("L {}", inp.p0),
        3 => format!("E {} {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3, inp.p4),
        _ => format!(
            "T {} {} {} {} {} {} {} {} {} {}",
            inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6, inp.p7, inp.p8, inp.p9
        ),
    }
}

fn signature_for(inp: &crate::case::CdfInput) -> &'static str {
    match inp.kind {
        0 => "cdf:patch",
        1 => "cdf:bounds",
        2 => "cdf:len",
        3 => "cdf:entry",
        _ => {
            let events = inp.p6 & 7;
            let ghost = (inp.p6 >> 7) & 1;
            let rxcap = inp.p9 >> 8;
            if ghost == 1 {
                "cdf:ghost"
            } else if inp.p0 == 0 {
                "cdf:absent"
            } else if events == 3 {
                "cdf:card"
            } else if inp.p8 > rxcap {
                "cdf:trunc"
            } else if inp.p7 == 0 {
                "cdf:timeout"
            } else {
                "cdf:frame"
            }
        }
    }
}

fn run_case(case: &CdfCase, mode: CdfMut) -> Result<CdfRun, String> {
    if !pins_ok() {
        return Ok(CdfRun {
            passed: false,
            failure_signature: Some("cdf:pin".into()),
            transcript_sha: String::new(),
        });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        input.push_str(&cdf_input_line(inp));
        input.push('\n');
        expected.push(cdf_expected(inp));
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-cdf-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(CdfRun {
            passed: false,
            failure_signature: Some("cdf:driver_crash".into()),
            transcript_sha: String::new(),
        });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_CDF_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("CDF MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp).to_string());
            break;
        }
    }
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("cdf:frame".into());
    }
    Ok(CdfRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: format!("{:08x}", fnv32(stdout.as_bytes())),
    })
}

pub fn run_cdf(case: &CdfCase, mode: CdfMut) -> Result<CdfRun, String> {
    run_case(case, mode)
}

pub fn run_cdf_clean(case: &CdfCase, _mutate: bool) -> Result<CdfRun, String> {
    run_case(case, CdfMut::Clean)
}

/// One tripwire per mutation family: the operand patch, the ready masks,
/// the header/len byte order, the three buffer bounds, the length gate,
/// the store/drop split, the availability clamp and latch, the timeout
/// dirty, the TX_FULL reason, the socket-`$FF` refusal, the ERROR drain,
/// the event bound, resync control/clear/dead-sync, PING expect, the
/// badop and absent gates and the truncation signal.
pub fn cdf_witness_case() -> CdfCase {
    CdfCase {
        inputs: crate::case::cdf_witness_inputs(),
    }
}

pub const CDF_MAX: usize = CDF_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = cdf_witness_case();
        assert!(case.in_support());
        let r = run_cdf(&case, CdfMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = cdf_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in CDF_MUTATIONS {
            let r = run_cdf(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 5, "distinct signatures: {sigs:?}");
    }
}
