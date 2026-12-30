#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3540: W5100 TX hardware-contract verification for the shipped w5100.drv.

The track P1-W5100-TX-RING-PIPELINE-HW-VERIFY covers the A2-3019/A2-3215
two-SEND-before-SEND_OK experiment, which was reverted by A2-3276.  Its two
hardware hazards cannot be resolved by a HOST run against real silicon:
  * the W5100 has no queue for a second SEND while the first is in progress
    (SOCK_BUSY); the rejected design assumed an overlapping SEND is accepted;
  * Sn_IR.SEND_OK is a single latched bit cleared by writing $10, so a
    software pending count leaks a phantom slot when completions coalesce.
This suite implements the HOST side of the track as an executable hardware
contract for the driver that is actually shipped:
  * it builds os/maux/direct/drv/w5100.s with the pinned cc65 toolchain;
  * when the workstation card is staged it extracts /lib/drv/w5100.drv,
    requires it to be byte-identical to the fresh source build, and runs the
    contract harness on those exact shipped bytes (shipped-binary-testing);
  * a W5100 socket-0 model withholds SEND_OK until the test completes it,
    rejects an overlapping SEND as SOCK_BUSY (sticky Sn_CR), keeps the
    single-bit SEND_OK latch, and models Sn_TX_FSR/Sn_TX_WR/Sn_TX_RD plus the
    2 KiB TX ring wrap;
  * the shipped driver must keep exactly one SEND in flight: a second write
    while SEND_OK is withheld spins the bounded 64-poll window, returns
    SKE_AGAIN ($E4), issues no second SEND, and leaves Sn_TX_WR/ring bytes
    unchanged; STAT reports CONN without OUT; a latched SEND_OK is consumed by
    sk_look before the next SEND; a late SEND_OK inside the poll window is
    observed and the next SEND is queued in the same call; TIMEOUT while
    pending returns SKE_IO ($27) without waiting or issuing SEND; close with
    a pending SEND issues DISCON only; wrapped 512-byte segments land intact;
  * negative controls drive the model directly to prove it detects the
    rejected overlapping-SEND pattern (SOCK_BUSY sticky Sn_CR, one SEND_OK
    latch for two requested SENDs, phantom 2-slot software count), so the
    positive assertions are not vacuous.

Cardless host-only checkouts still build and run the source driver; a staged
card with a different /lib/drv/w5100.drv fails closed.  No guest bytes are
changed and no MAME boot is performed.  A missing toolchain/gcc/vrEmu6502
source is a setup failure (exit 2), never a silent pass.
"""
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
VR = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
CARD_CANDIDATES = [
    ROOT / "build" / "disks" / "maux-direct-workstation.hdv",
    ROOT / "build" / "workstation-test" / "ws.hdv",
]

HARNESS_C = r'''/* A2-3540: W5100 TX hardware-contract model for the shipped w5100.drv. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "vrEmu6502.h"

#define SKE_IO 0x27
#define SKE_AGAIN 0xE4
#define SKS_IN 0x01
#define SKS_OUT 0x02
#define SKS_HUP 0x04
#define SKS_ERR 0x08
#define SKS_CONN 0x10
#define SKS_TIMEO 0x20
#define RING 2048
#define BUF 0x3000

static uint8_t drv_img[0x1D00];
static size_t drv_len;
static uint8_t ram[65536], chip[32768], mode, arhi, arlo;
static int card_slot, bad_io, c3_access, checks, failures;
static unsigned slot_writes[8], dat_ops, ir_reads, cr_writes;
static uint16_t g_init, g_mb;
static VrEmu6502 *cpu;

/* W5100 socket-0 TX hardware model.  send_busy is the chip's one-SEND slot;
 * SEND_OK/TIMEOUT live in the single chip[0x402] latch (write-1-to-clear). */
static bool send_busy;
static unsigned sends_accepted, sends_overlapped, sends_completed;
static unsigned send_ok_events, disconnect_cmds;
static uint16_t pending_end;
static unsigned complete_on_ir_read;
static uint16_t last_ret_a;

static uint16_t word(unsigned a) { return (uint16_t)(chip[a] << 8 | chip[a+1]); }
static void putword(unsigned a, uint16_t v) { chip[a]=(uint8_t)(v>>8); chip[a+1]=(uint8_t)v; }

static void recompute_fsr(void) {
    uint16_t rd = word(0x422), wr = word(0x424);
    uint16_t used = (uint16_t)((wr - rd) & 0x7FF);
    putword(0x420, (uint16_t)(RING - used));
}

static bool model_complete_send(void) {
    if (!send_busy) return false;
    send_busy = false;
    sends_completed++;
    send_ok_events++;
    putword(0x422, pending_end);
    recompute_fsr();
    chip[0x402] |= 0x10;                /* Sn_IR.SEND_OK, single sticky latch */
    return true;
}

static void model_command(uint8_t cmd) {
    cr_writes++;
    switch (cmd) {
    case 0x10:                          /* CLOSE */
        chip[0x403] = 0;
        chip[0x402] = 0;
        send_busy = false;
        putword(0x422, 0); putword(0x424, 0); putword(0x420, RING);
        chip[0x401] = 0;
        return;
    case 0x08:                          /* DISCON: abort pending TX, send FIN */
        disconnect_cmds++;
        chip[0x403] = 0x18;             /* FIN_WAIT */
        chip[0x402] = 0;
        send_busy = false;
        putword(0x422, 0); putword(0x424, 0); putword(0x420, RING);
        chip[0x401] = 0;
        return;
    case 0x01:                          /* OPEN: rings reset to empty */
        chip[0x403] = chip[0x400] == 1 ? 0x13 : chip[0x400] == 3 ? 0x32 : 0x22;
        chip[0x402] = 0;
        send_busy = false;
        putword(0x422, 0); putword(0x424, 0); putword(0x420, RING);
        chip[0x401] = 0;
        return;
    case 0x04:                          /* CONNECT */
        chip[0x403] = 0x17;             /* ESTABLISHED */
        chip[0x401] = 0;
        return;
    case 0x20: {                        /* SEND */
        uint16_t start = word(0x422), end = word(0x424);
        uint16_t n = (uint16_t)((end - start) & 0x7FF);
        if (send_busy) {
            /* Real silicon has no second SEND queue before the first reports
             * SEND_OK: SOCK_BUSY keeps Sn_CR latched and the command is lost. */
            sends_overlapped++;
            chip[0x401] = 0x20;
            return;
        }
        if (n == 0 || n > RING) { chip[0x401] = 0; return; }
        send_busy = true;
        pending_end = end;
        sends_accepted++;
        putword(0x420, (uint16_t)(RING - n));
        chip[0x401] = 0;
        return;
    }
    default:
        chip[0x401] = 0;
        return;
    }
}

static uint8_t readmem(uint16_t a, bool dbg) {
    unsigned slot, reg, at;
    if (!dbg && a >= 0xC300 && a < 0xC400) c3_access++;
    if (a < 0xC090 || a >= 0xC100 || dbg) return ram[a];
    slot = (a - 0xC080) >> 4; reg = a & 15;
    if (reg < 4 || reg > 7) { bad_io++; return 0; }
    if ((int)slot != card_slot) return 0;
    if (reg == 4) return mode;
    if (reg == 5) return arhi;
    if (reg == 6) return arlo;
    at = ((unsigned)arhi << 8 | arlo) & 0x7fff;
    if (at == 0x402) {
        ir_reads++;
        if (complete_on_ir_read && ir_reads >= complete_on_ir_read) {
            complete_on_ir_read = 0;
            model_complete_send();
        }
    }
    if (mode & 2) { unsigned next = (at + 1) & 0x7fff; arhi = (uint8_t)(next >> 8); arlo = (uint8_t)next; }
    return chip[at];
}

static void writemem(uint16_t a, uint8_t v) {
    unsigned slot, reg, at;
    if (a < 0xC090 || a >= 0xC100) { ram[a] = v; return; }
    slot = (a - 0xC080) >> 4; reg = a & 15;
    if (reg < 4 || reg > 7) { bad_io++; return; }
    slot_writes[slot]++;
    if ((int)slot != card_slot) return;
    if (reg == 4) { mode = v; return; }
    if (reg == 5) { arhi = v; return; }
    if (reg == 6) { arlo = v; return; }
    dat_ops++;
    at = ((unsigned)arhi << 8 | arlo) & 0x7fff;
    if (at == 0x401) model_command(v);
    else if (at == 0x402) chip[at] &= (uint8_t)~v;
    else chip[at] = v;
    if (mode & 2) { unsigned next = (at + 1) & 0x7fff; arhi = (uint8_t)(next >> 8); arlo = (uint8_t)next; }
}

static void check(bool ok, const char *s) {
    checks++;
    if (!ok) { fprintf(stderr, "FAIL %s\n", s); failures++; }
}

static void checkf(bool ok, const char *fmt, ...) {
    va_list ap;
    checks++;
    if (ok) return;
    failures++;
    if (failures > 40) return;
    fprintf(stderr, "FAIL ");
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
}

static bool call_addr(uint16_t addr, uint8_t op, uint8_t x, bool cli, const char *tag) {
    uint8_t stub[] = {0xA2,0xF0,0x9A, cli ? 0x58 : 0x78, 0xD8,
                      0xA2,x, 0xA9,op, 0x20,(uint8_t)addr,(uint8_t)(addr>>8),
                      0x4C,0x20,0x03};
    unsigned ticks = 0;
    ram[0xFFFE] = 0; ram[0xFFFF] = 4; ram[0x70] = 0;
    memcpy(ram + 0x300, stub, sizeof stub);
    vrEmu6502Reset(cpu);
    for (int i = 0; i < 8; i++) vrEmu6502Tick(cpu);
    vrEmu6502SetPC(cpu, 0x300);
    while (vrEmu6502GetPC(cpu) != 0x320 && ticks++ < 2000000) {
        *vrEmu6502Int(cpu) = IntCleared;
        vrEmu6502Tick(cpu);
    }
    *vrEmu6502Int(cpu) = IntCleared;
    checkf(ticks < 2000000, "%s: bounded driver call (%u ticks)", tag, ticks);
    checkf(vrEmu6502GetStackPointer(cpu) == 0xF0, "%s: stack restored", tag);
    checkf(!!(vrEmu6502GetStatus(cpu) & FlagI) == !cli, "%s: interrupt state restored", tag);
    checkf(!!(vrEmu6502GetStatus(cpu) & FlagD) == false, "%s: decimal state cleared", tag);
    last_ret_a = vrEmu6502GetAcc(cpu);
    return !(vrEmu6502GetStatus(cpu) & FlagC);
}

static bool load_driver(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "a2-3540 harness: cannot open %s\n", path); return false; }
    drv_len = fread(drv_img, 1, sizeof drv_img, f);
    fclose(f);
    if (drv_len < 40 || memcmp(drv_img, "A2DV", 4) != 0) {
        fprintf(stderr, "a2-3540 harness: bad driver image %s\n", path);
        return false;
    }
    uint16_t load = (uint16_t)(drv_img[8] | drv_img[9] << 8);
    uint16_t size = (uint16_t)(drv_img[10] | drv_img[11] << 8);
    uint16_t init = (uint16_t)(drv_img[12] | drv_img[13] << 8);
    uint16_t entry = (uint16_t)(drv_img[14] | drv_img[15] << 8);
    uint16_t mb = (uint16_t)(drv_img[24] | drv_img[25] << 8);
    if (load != 0xE200 || size != drv_len || init < 0xE200 || init >= 0xE200 + drv_len ||
        entry < 0xE200 || entry >= 0xE200 + drv_len ||
        mb < 0xE200 || mb >= 0xE200 + drv_len) {
        fprintf(stderr, "a2-3540 harness: inconsistent driver header "
                "(load=%04x size=%04x file=%zu init=%04x entry=%04x mb=%04x)\n",
                load, size, drv_len, init, entry, mb);
        return false;
    }
    g_init = init; g_mb = mb;
    return true;
}

static uint16_t fresh_init(void) {
    memset(ram, 0, sizeof ram);
    memcpy(ram + 0xE200, drv_img, drv_len);
    for (int s = 1; s <= 7; s++) ram[0x31A + s] = 1;
    card_slot = 3;
    memset(chip, 0, sizeof chip);
    mode = 0; arhi = 0x12; arlo = 0x34;
    chip[0x17] = 7; chip[0x18] = 0xD0; chip[0x19] = 8;
    putword(0x420, RING); putword(0x422, 0); putword(0x424, 0);
    send_busy = false;
    sends_accepted = sends_overlapped = sends_completed = 0;
    send_ok_events = disconnect_cmds = 0;
    pending_end = 0; complete_on_ir_read = 0; last_ret_a = 0;
    bad_io = c3_access = 0; ir_reads = cr_writes = dat_ops = 0;
    memset(slot_writes, 0, sizeof slot_writes);
    check(call_addr(g_init, 0, 0, false, "init"), "driver init");
    return (uint16_t)(ram[0xE0FE] | ram[0xE0FF] << 8);
}

static int hook_open_tcp(uint16_t hook) {
    memset(ram + 0xE0E0, 0, 14);
    ram[0xE0E5] = 0x19; ram[0xE0E6] = 0x64;          /* local 6500 */
    memcpy(ram + 0xE0E7, "\x0a\x2a\x00\x01", 4);     /* peer 10.42.0.1 */
    ram[0xE0EB] = 0x12; ram[0xE0EC] = 0x34;          /* peer 4660 */
    ram[0xE0ED] = 1;                                 /* TCP */
    bool ok = call_addr(hook, 1, 0, true, "tcp open");
    int h = last_ret_a;
    checkf(ok && h == 0 && chip[0x400] == 1 && chip[0x414] == 1 && chip[0x403] == 0x17,
           "tcp socket 0 open/connect (ok=%d h=%d mr=%02x proto=%02x sr=%02x)",
           ok, h, chip[0x400], chip[0x414], chip[0x403]);
    return h;
}

static void set_pb(uint16_t buf, unsigned len) {
    memset(ram + 0xE0E0, 0, 5);
    ram[0xE0E0] = (uint8_t)buf; ram[0xE0E1] = (uint8_t)(buf >> 8);
    ram[0xE0E3] = (uint8_t)len; ram[0xE0E4] = (uint8_t)(len >> 8);
}

static bool do_hook(uint16_t hook, uint8_t op, int h, const char *tag) {
    return call_addr(hook, op, (uint8_t)h, true, tag);
}

static void fill_pattern(unsigned seed) {
    for (unsigned i = 0; i < 512; i++)
        ram[BUF + i] = (uint8_t)(seed + i * 29 + (i >> 4));
}

static void check_pattern(uint16_t off, unsigned seed, unsigned n, const char *what) {
    unsigned bad = 0, first = 0;
    for (unsigned i = 0; i < n; i++) {
        uint8_t exp = (uint8_t)(seed + i * 29 + (i >> 4));
        uint8_t got = chip[0x4000 + ((off + i) & 0x7FF)];
        if (got != exp) { if (!bad) first = i; bad++; }
    }
    checkf(bad == 0, "%s: %u mismatched bytes (first at %u)", what, bad, first);
}

static void test_driver_identity(void) {
    uint16_t hook = fresh_init();
    check(hook != 0, "init installed socket hook");
    check(ram[g_mb] == 3 && mode == 3, "slot 3 detected, indirect auto-increment");
    check(chip[0x1A] == 0x55 && chip[0x1B] == 0x55, "TMSR/RMSR 2 KiB allocation");
    check(memcmp(chip + 1, ram + g_mb + 1, 18) == 0, "default profile readback");
    check(slot_writes[3] > 0 && slot_writes[1] == 0 && slot_writes[2] == 0 &&
          slot_writes[4] == 0 && slot_writes[5] == 0 && slot_writes[6] == 0 &&
          slot_writes[7] == 0, "init touched only slot 3 indirect I/O");
    check(c3_access == 0 && bad_io == 0, "no ROM or unrelated I/O on init");
}

static void test_one_in_flight(void) {
    uint16_t hook = fresh_init();
    int h = hook_open_tcp(hook);
    fill_pattern(0x11);
    set_pb(BUF, 512);
    bool ok = do_hook(hook, 3, h, "write1");
    checkf(ok, "first 512-byte write accepted");
    checkf(sends_accepted == 1 && sends_completed == 0 && send_busy,
           "first SEND queued with SEND_OK withheld (accepted=%u completed=%u busy=%d)",
           sends_accepted, sends_completed, send_busy);
    checkf(word(0x424) == 0x0200 && word(0x420) == 0x0600 && (chip[0x402] & 0x10) == 0,
           "TX_WR=0200 FSR=0600 SEND_OK withheld (wr=%04x fsr=%04x ir=%02x)",
           word(0x424), word(0x420), chip[0x402]);
    check_pattern(0, 0x11, 512, "first segment in TX ring");

    ok = do_hook(hook, 0, h, "stat1");
    checkf(ok && last_ret_a == SKS_CONN,
           "stat with one SEND in flight is CONN only (a=%02x)", last_ret_a);
    checkf((last_ret_a & SKS_OUT) == 0, "stat suppresses OUT while SEND pending");
    checkf(sends_accepted == 1 && sends_overlapped == 0, "status polls issued no SEND");

    fill_pattern(0xEE);
    set_pb(BUF, 512);
    unsigned ir0 = ir_reads, cr0 = cr_writes;
    ok = do_hook(hook, 3, h, "write2-pending");
    unsigned polls = ir_reads - ir0;
    checkf(!ok && last_ret_a == SKE_AGAIN,
           "second write while SEND pending returns SKE_AGAIN (ok=%d a=%02x)", ok, last_ret_a);
    checkf(polls >= 64 && polls <= 66, "sk_sent bounded poll window (%u Sn_IR reads)", polls);
    checkf(sends_accepted == 1 && sends_overlapped == 0 && cr_writes == cr0,
           "no second SEND while first pending (accepted=%u overlap=%u cr_delta=%u)",
           sends_accepted, sends_overlapped, cr_writes - cr0);
    checkf(word(0x424) == 0x0200 && word(0x420) == 0x0600,
           "refused write left TX_WR/FSR unchanged");
    check_pattern(0, 0x11, 512, "pending write did not overwrite TX ring");

    checkf(model_complete_send(), "model completed first SEND");
    checkf(word(0x422) == 0x0200 && word(0x420) == 0x0800 && (chip[0x402] & 0x10),
           "completion advanced TX_RD and raised SEND_OK");
    fill_pattern(0x22);
    set_pb(BUF, 512);
    ok = do_hook(hook, 3, h, "write3");
    checkf(ok, "write after SEND_OK accepted");
    checkf(sends_accepted == 2 && sends_completed == 1 && send_busy && sends_overlapped == 0,
           "sk_look retired SEND_OK before new SEND (accepted=%u completed=%u overlap=%u)",
           sends_accepted, sends_completed, sends_overlapped);
    checkf((chip[0x402] & 0x10) == 0, "new SEND cleared the observed SEND_OK latch");
    checkf(word(0x424) == 0x0400 && word(0x420) == 0x0600,
           "second SEND queued at TX_WR=0400 FSR=0600");
    check_pattern(0, 0x11, 512, "first segment preserved");
    check_pattern(0x200, 0x22, 512, "second segment in TX ring");

    ok = do_hook(hook, 0, h, "stat2");
    checkf(ok && last_ret_a == SKS_CONN,
           "stat with second SEND pending is CONN only (a=%02x)", last_ret_a);
    checkf(model_complete_send(), "model completed second SEND");
    ok = do_hook(hook, 0, h, "stat3");
    checkf(ok && last_ret_a == (SKS_CONN | SKS_OUT),
           "stat after completion reports CONN|OUT (a=%02x)", last_ret_a);
    checkf((chip[0x402] & 0x10) == 0, "stat cleared the SEND_OK latch");
    checkf(word(0x422) == 0x0400 && word(0x420) == 0x0800 && !send_busy,
           "second completion retired TX_RD=0400 FSR=0800");

    fill_pattern(0x33);
    set_pb(BUF, 512);
    ok = do_hook(hook, 3, h, "write4");
    checkf(ok && sends_accepted == 3 && sends_overlapped == 0,
           "third sequential SEND accepted (accepted=%u overlap=%u)",
           sends_accepted, sends_overlapped);
    check_pattern(0x400, 0x33, 512, "third segment in TX ring");
    checkf(model_complete_send(), "model completed third SEND");
    ok = do_hook(hook, 0, h, "stat4");
    checkf(ok && last_ret_a == (SKS_CONN | SKS_OUT),
           "window fully recovered after sequential sends (a=%02x)", last_ret_a);
    checkf(c3_access == 0 && bad_io == 0, "contract scenario touched only slot 3 indirect I/O");
}

static void test_deferred_wait(void) {
    uint16_t hook = fresh_init();
    int h = hook_open_tcp(hook);
    fill_pattern(0x44);
    set_pb(BUF, 512);
    checkf(do_hook(hook, 3, h, "dw write1") && sends_accepted == 1 && send_busy,
           "deferred wait: first SEND pending");
    fill_pattern(0x55);
    set_pb(BUF, 512);
    complete_on_ir_read = ir_reads + 8;
    bool ok = do_hook(hook, 3, h, "dw write2");
    checkf(complete_on_ir_read == 0, "model delivered SEND_OK during poll window");
    checkf(ok && sends_accepted == 2 && sends_completed == 1 && sends_overlapped == 0,
           "write waits for late SEND_OK then queues next (ok=%d acc=%u cmp=%u ov=%u)",
           ok, sends_accepted, sends_completed, sends_overlapped);
    checkf(word(0x424) == 0x0400 && (chip[0x402] & 0x10) == 0,
           "late completion consumed before second SEND (wr=%04x ir=%02x)",
           word(0x424), chip[0x402]);
    check_pattern(0, 0x44, 512, "deferred wait: first segment");
    check_pattern(0x200, 0x55, 512, "deferred wait: second segment");
    checkf(model_complete_send(), "deferred wait: complete second SEND");
}

static void test_timeout_and_close(void) {
    uint16_t hook = fresh_init();
    int h = hook_open_tcp(hook);
    fill_pattern(0x66);
    set_pb(BUF, 512);
    checkf(do_hook(hook, 3, h, "to write1") && sends_accepted == 1 && send_busy,
           "timeout: first SEND pending");
    chip[0x402] |= 0x08;                            /* Sn_IR.TIMEOUT */
    fill_pattern(0x77);
    set_pb(BUF, 512);
    unsigned ir0 = ir_reads, cr0 = cr_writes;
    bool ok = do_hook(hook, 3, h, "to write2");
    checkf(!ok && last_ret_a == SKE_IO,
           "TIMEOUT while pending returns SKE_IO (ok=%d a=%02x)", ok, last_ret_a);
    checkf(ir_reads - ir0 <= 2, "TIMEOUT detected without 64-poll wait (%u Sn_IR reads)",
           ir_reads - ir0);
    checkf(sends_accepted == 1 && sends_overlapped == 0 && cr_writes == cr0 &&
           word(0x424) == 0x0200,
           "TIMEOUT refusal issued no SEND and left TX_WR");
    check_pattern(0, 0x66, 512, "TIMEOUT refusal did not overwrite ring");
    ok = do_hook(hook, 0, h, "to stat");
    checkf(ok && last_ret_a == (SKS_ERR | SKS_TIMEO | SKS_IN | SKS_CONN) &&
           !(last_ret_a & SKS_OUT),
           "stat exposes TIMEOUT/ERR/IN/CONN without OUT (a=%02x)", last_ret_a);
    checkf(sends_overlapped == 0, "timeout status issued no SEND");
    ok = do_hook(hook, 4, h, "to close");
    checkf(ok && disconnect_cmds == 1 && !send_busy && sends_overlapped == 0,
           "close with pending SEND sends DISCON only (ok=%d discon=%u overlap=%u)",
           ok, disconnect_cmds, sends_overlapped);

    hook = fresh_init();
    h = hook_open_tcp(hook);
    fill_pattern(0x88);
    set_pb(BUF, 512);
    checkf(do_hook(hook, 3, h, "close write1") && sends_accepted == 1 && send_busy,
           "close: healthy SEND pending");
    ok = do_hook(hook, 4, h, "close while pending");
    checkf(ok && disconnect_cmds == 1 && !send_busy && sends_overlapped == 0,
           "close aborts pending SEND without overlap (ok=%d discon=%u overlap=%u)",
           ok, disconnect_cmds, sends_overlapped);
    checkf(bad_io == 0 && c3_access == 0, "timeout/close scenarios touched only slot 3");
}

static void test_ring_wrap(void) {
    uint16_t hook = fresh_init();
    int h = hook_open_tcp(hook);
    putword(0x422, 0x0700); putword(0x424, 0x0700); putword(0x420, RING);
    fill_pattern(0x99);
    set_pb(BUF, 512);
    bool ok = do_hook(hook, 3, h, "wrap write");
    checkf(ok && sends_accepted == 1 && sends_overlapped == 0,
           "wrapped TX write queued one SEND");
    checkf(word(0x424) == 0x0900 && word(0x420) == 0x0600,
           "wrapped TX_WR=0900 FSR=0600 (wr=%04x fsr=%04x)",
           word(0x424), word(0x420));
    check_pattern(0x700, 0x99, 512, "wrapped TX bytes across ring end");
    checkf(model_complete_send() && word(0x422) == 0x0900 && word(0x420) == 0x0800,
           "wrapped completion advances TX_RD=0900 FSR=0800");
}

static void test_model_negative_controls(void) {
    fresh_init();
    chip[0x400] = 1; chip[0x403] = 0x17;
    putword(0x420, RING); putword(0x422, 0); putword(0x424, 0x0200);
    model_command(0x20);
    checkf(sends_accepted == 1 && send_busy && sends_overlapped == 0 && chip[0x402] == 0,
           "negative control: first SEND accepted with SEND_OK withheld");
    putword(0x424, 0x0400);                         /* second queued segment too early */
    model_command(0x20);
    checkf(sends_overlapped == 1 && sends_accepted == 1 && send_busy && chip[0x401] == 0x20,
           "model rejects overlapping SEND as SOCK_BUSY (overlap=%u accepted=%u cr=%02x)",
           sends_overlapped, sends_accepted, chip[0x401]);
    unsigned completed_before = sends_completed;
    check(model_complete_send(), "model completes only the accepted first SEND");
    checkf(sends_completed == completed_before + 1 && send_ok_events == 1 &&
           (chip[0x402] & 0x10),
           "only one SEND_OK latch raised for two requested SENDs");
    unsigned sw_pending = 2;                        /* A2-3019 two-slot software count */
    if (chip[0x402] & 0x10) sw_pending--;
    chip[0x402] &= (uint8_t)~0x10;                  /* driver-style W1C */
    checkf(sw_pending == 1 && word(0x424) == 0x0400 && word(0x422) == 0x0200,
           "2-slot software count leaks phantom pending (sw_pending=%u rd=%04x wr=%04x)",
           sw_pending, word(0x422), word(0x424));
    checkf(!send_busy, "model has no second completion to retire the phantom slot");
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s w5100.drv\n", argv[0]);
        return 2;
    }
    if (!load_driver(argv[1])) return 2;
    cpu = vrEmu6502New(CPU_W65C02, readmem, writemem);
    if (!cpu) { fprintf(stderr, "a2-3540 harness: cannot create 6502\n"); return 2; }
    test_driver_identity();
    test_one_in_flight();
    test_deferred_wait();
    test_timeout_and_close();
    test_ring_wrap();
    test_model_negative_controls();
    checkf(c3_access == 0 && bad_io == 0, "whole run touched only slot 3 indirect I/O");
    printf("a2-3540 harness: %d checks, %d failed; one-in-flight SEND invariant held; "
           "overlap model raised SOCK_BUSY + one SEND_OK latch\n", checks, failures);
    vrEmu6502Destroy(cpu);
    return failures ? 1 : 0;
}
'''


class SetupError(Exception):
    pass


def run_cmd(cmd, timeout=300, env=None, cwd=None, stdin_bytes=None):
    return subprocess.run(cmd, capture_output=True, timeout=timeout, env=env, cwd=cwd,
                          input=stdin_bytes)


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def build_driver(work: Path) -> Path:
    out = work / "drv"
    p = run_cmd(["bash", "scripts/build-direct-drivers.sh", str(out)], timeout=180, cwd=str(ROOT))
    if p.returncode != 0:
        raise SetupError(
            "build-direct-drivers.sh failed (rc=%d):\n%s\n%s"
            % (p.returncode,
               p.stdout.decode("utf-8", "replace")[-2000:],
               p.stderr.decode("utf-8", "replace")[-2000:]))
    drv = out / "w5100.drv"
    if not drv.is_file():
        raise SetupError("build-direct-drivers.sh did not produce %s" % drv)
    return drv


def find_card():
    env_card = os.environ.get("A2_3540_HDV")
    if env_card:
        p = Path(env_card)
        if p.is_file() and p.stat().st_size > 0:
            return p
        raise SetupError("A2_3540_HDV is missing/empty: %s" % p)
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p
    return None


def ensure_a2minix(work: Path) -> Path:
    go = shutil.which("go")
    if not go:
        raise SetupError("go toolchain not found on PATH (needed to extract card driver)")
    a2m = work / "a2minix"
    env = os.environ.copy()
    env["GOCACHE"] = str(ROOT / "build" / "gocache")
    env["GOPATH"] = str(ROOT / "build" / "gopath")
    env["GOFLAGS"] = "-buildvcs=false"
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    (ROOT / "build" / "gocache").mkdir(parents=True, exist_ok=True)
    (ROOT / "build" / "gopath").mkdir(parents=True, exist_ok=True)
    p = run_cmd([go, "build", "-buildvcs=false", "-o", str(a2m), "./cmd/a2minix"],
                timeout=300, env=env, cwd=str(ROOT))
    if p.returncode != 0:
        raise SetupError("a2minix build failed:\n%s"
                         % p.stderr.decode("utf-8", "replace")[-2000:])
    return a2m


def extract_card_driver(card: Path, work: Path) -> bytes:
    a2m = ensure_a2minix(work)
    p = run_cmd([str(a2m), "cat", str(card), "/lib/drv/w5100.drv"], timeout=120)
    if p.returncode != 0 or len(p.stdout) < 40:
        raise SetupError("cannot extract /lib/drv/w5100.drv from %s (rc=%d, %d B): %s"
                         % (card, p.returncode, len(p.stdout),
                            p.stderr.decode("utf-8", "replace")[-1000:]))
    return p.stdout


def compile_harness(work: Path) -> Path:
    gcc = shutil.which("gcc")
    if not gcc:
        raise SetupError("gcc not found on PATH")
    if not (VR / "vrEmu6502.c").is_file() or not (VR / "vrEmu6502.h").is_file():
        raise SetupError("vrEmu6502 source missing under %s" % VR)
    src = work / "harness.c"
    src.write_text(HARNESS_C, encoding="utf-8")
    exe = work / "w5100_tx_contract"
    p = run_cmd([gcc, "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
                 "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
                 "-I", str(VR), "-o", str(exe), str(src), str(VR / "vrEmu6502.c")],
                timeout=180)
    if p.returncode != 0:
        raise SetupError("harness compile failed:\n%s"
                         % p.stderr.decode("utf-8", "replace")[-3000:])
    return exe


def main() -> int:
    (ROOT / "build").mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3540-w5100-tx-", dir=str(ROOT / "build")))
    try:
        built = build_driver(work)
        built_bytes = built.read_bytes()
        print("a2-3540: source-built w5100.drv %d B sha256 %s"
              % (len(built_bytes), sha256_hex(built_bytes)))
        card = find_card()
        if card is not None:
            card_bytes = extract_card_driver(card, work)
            try:
                card_disp = str(card.relative_to(ROOT))
            except ValueError:
                card_disp = str(card)
            print("a2-3540: card %s /lib/drv/w5100.drv %d B sha256 %s"
                  % (card_disp, len(card_bytes), sha256_hex(card_bytes)))
            if card_bytes != built_bytes:
                print("A2-3540: FAIL shipped card /lib/drv/w5100.drv differs from source build",
                      file=sys.stderr)
                return 1
            run_bytes = card_bytes
            mode = "shipped card driver (byte-identical to source build)"
        else:
            print("a2-3540: no staged workstation card; exercising source-built driver")
            run_bytes = built_bytes
            mode = "source-built driver (checkout has no staged card)"
        run_drv = work / "w5100.tested.drv"
        run_drv.write_bytes(run_bytes)
        exe = compile_harness(work)
        p = run_cmd([str(exe), str(run_drv)], timeout=180)
        out = p.stdout.decode("utf-8", "replace")
        err = p.stderr.decode("utf-8", "replace")
        if out:
            sys.stdout.write(out)
        if err:
            sys.stderr.write(err)
        if p.returncode != 0:
            print("A2-3540: FAIL (harness rc=%d)" % p.returncode, file=sys.stderr)
            return 1
        if "0 failed" not in out:
            print("A2-3540: FAIL (harness did not report 0 failed)", file=sys.stderr)
            return 1
        print("A2-3540: PASS (%s; %d B sha256 %s; 0 MAME boots)"
              % (mode, len(run_bytes), sha256_hex(run_bytes)))
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except SetupError as exc:
        print("A2-3540: SETUP ERROR: %s" % exc, file=sys.stderr)
        sys.exit(2)
