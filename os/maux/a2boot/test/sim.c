#define _GNU_SOURCE
/* sim.c -- test fixture: enough of an Apple //e to boot a2boot (A2-878) and
 * the ProDOS-free maux kernel (A2-879) and to type at them. a2emu65 cannot
 * type, and has no disk, timer, 80STORE or PAGE2.
 *
 *   sim BOOTSECTOR CARDROM VOLUME [options]
 *     --on TEXT KEYS    when TEXT is on the screen, type KEYS (\r \e \b \t \xHH); in
 *                       order, one pair after another
 *     --stale TEXT KEY  when TEXT is on the screen, latch KEY in $C000 with
 *                       the strobe still set, as the A2Pico2's menu key is
 *                       left by a reset; a $C010 write clears it, a $C000
 *                       read consumes it (A2-1341)
 *     --until TEXT      stop when TEXT is on the screen
 *     --getdents        turn a READ of $130-$133 bytes into PD_GETDENTS ($DC),
 *                       flags = the low two bits (A2-3756 test hook)
 *     --settle N        wait N cycles after typed keys before the next step
 *     --max N           cycle limit
 *     --banks N         RamWorks banks (default 64); 0 = no aux memory
 *     --nmos            an NMOS 6502
 *     --stuck N         aux bank N has a stuck bit in page $40
 *     --reboot          at the first reset-vector jump, do what the card ROM
 *                       does then: CLI, and boot block 0 again
 *     --mockingboard    a 6522 timer 1 in slot 4, and the //e ROM's IRQ entry
 *     --unit2 FILE      a second, read-only SmartPort disk (up to 16 MiB)
 *     --unit2-rw        (A2-1294) unit 2 is writeable: STATUS reports it
 *                       so and WRITE goes to the in-memory copy (the disk
 *                       FILE is never written back), which is what the
 *                       `bye -u N` chain boot needs to mount it as root
 *     --unit2-rw FILE   the same, writable (A2-958); --save-unit2 FILE writes it there when
 *                       stopping
 *     --net1            (with --w5100) the W5100's socket 1 is a UDP socket on the loopback:
 *                       "SIMNET1 udp 127.0.0.1:PORT"; it answers whoever sent last (A2-958)
 *     --net PORT        socket 0 of the W5100 as UDP on the loopback to a host server at
 *                       PORT (A2-935); --net-ctl: datagrams not the server's are the
 *                       controller's (A2-944), faults armable by "ARM KIND N" lines
 *     --net-wait MS     how long to wait for a first answer (default 300)
 *     --fill ADDR LEN BYTE  main memory ADDR.. starts as BYTE, not zero (A2-944)
 *     --dirty-fill PATTERN  A2-2120: pre-fill auxiliary RAM banks 1..banks-1
 *                       (process ZP, stack, heap, .bss, .noinit) at $0000-$BFFF
 *                       before boot; bank 0 is the kernel annex, not process
 *                       RAM. PATTERN is a byte 0xNN, alt (0xAA/0x55 alternating
 *                       by address), or lfsr (8-bit LFSR, seed 1, taps 0xB8).
 *                       Loaded text/rodata/data overwrite their bytes; crt0
 *                       clears .bss; .noinit stays poisoned.
 *     --fill-aux BYTE   A2-2118: every aux bank starts as BYTE, not zero
 *                       (dirty-RAM tests: code that reads memory it never
 *                       wrote, e.g. a .noinit table, sees garbage)
 *     --bridge          standard input is a control channel (RESET/QUIT/ARM lines;
 *                       end of file is QUIT); prints "SIMNET udp ..." for --net
 *     --ssc-pty         the SSC's far end is a pty this sim owns: "SIMSSC NAME" (A2-944)
 *     --ssc FILE        a Super Serial Card in slot 2: what is sent goes to
 *                       FILE; COMMAND and CONTROL are printed (STATE line)
 *     --ssc-wire FILE DELAY  paced 9600/19200 8N1 peer, DELAY cycles after RX IRQ enabled
 *     --ssc-noirq       (A2-960) the card's IRQ jumper is off: status bit 7 is set as ever,
 *                       the CPU is not interrupted, so only polling takes a byte
 *     --ssc-inflight N  (A2-960) characters a sending peer may still deliver after RTS goes
 *                       high, the one being shifted included (it always arrives; default 1,
 *                       as MAME's null modem)
 *     --ssc-resume N    (A2-960) cycles the peer takes to start sending again after RTS
 *                       goes low (default 0)
 *     --ssc-peer FD     (A2-977) with --ssc: the 9600 baud peer of --ssc-wire is a live
 *                       program on the socket FD (a2slipd -listen, as MAME's null modem),
 *                       RTS and pacing as there; what the card sends goes to it. From the
 *                       first time RTS goes low the machine is held to 1.02 MHz of the
 *                       host's clock, so the peer's timers mean what they say
 *     --ssc-tap FILE    (A2-977) write "CMD xx @cycle pc=" for every write of the 6551's
 *                       command register and "RD xx @cycle pc=" for every byte read
 *     --ssc-txc         (A2-1141) model the 6551 transmitter control the way the
 *                       MAME card does: a COMMAND write with the enable bit clear
 *                       ($01, RTS high) stops the transmitter, TDRE stays low while
 *                       a character is pending, and DATA written while stopped never
 *                       reaches the wire. The default model ignores the bit, which
 *                       is why the A2-1123 regression passed the old gates
 *                       "WIRE ... unwatched=N": the longest RTS stayed low with the peer
 *                       sending and nothing reading the status register, in cycles
 *     --ssc-in WHEN BYTES  (up to 8) send BYTES to the SSC's receiver when WHEN
 *                       shows on the screen, or +N cycles after the last
 *                       input to it; \r \n \e \t \b \xHH as for --on, and
 *                       \h drops the carrier (DCD), \H puts it back
 *     --ssc-fd IN OUT   the SSC's far end is a program (A2-961): what it writes to
 *                       descriptor IN is received, what the card sends goes to
 *                       OUT; while nothing comes the CPU is slowed to the far
 *                       end's pace
 *     --nsc "YYYY-MM-DD HH:MM:SS"
 *                       a No-Slot Clock (DS1216E) under the CD ROM (A2-929):
 *                       a read of $C304 resets its pattern pointer, 64 reads
 *                       of $C300/$C301 (A0 = the bit, $5CA33AC55CA33AC5 LSB
 *                       first) enable it, then 64 reads of $C300 return the
 *                       clock in D0 (hundredths, seconds, minutes, hours,
 *                       day of week, date, month, year, BCD, LSB first). Only
 *                       while $C3xx is the internal ROM (SLOTC3ROM off or
 *                       INTCXROM on). The NSC line after STATE says what the
 *                       chip saw. Without it $C3xx is plain ROM: no clock
 *     --nsc-12h         the clock runs in 12-hour mode (bit 7, AM/PM bit 5)
 *     --disk2 FILE.nib  boot from a Disk II in slot 6 (A2-932), as its ROM does: read
 *                       track 0 sector 0 to $0800 and jump to $0801 with X=$60,
 *                       the drive spinning and the head on track 0. FILE is 35
 *                       tracks of 6,656 nibbles (a .nib; scripts/a2floppy.py makes
 *                       one from a .dsk). The disk turns, one nibble every 32
 *                       cycles; a read of the data latch gives the nibble under
 *                       the head with bit 7 set once, and with it clear until the
 *                       next one. The head moves with the phases ($C0E0-$C0E7,
 *                       half-tracks; a phase turned on beside the head pulls it).
 *                       The DISK2 line after STATE says how it went. Give the
 *                       other three positional arguments as /dev/null.
 *     --disk2-noise T S N  the first N tries to read sector S of track T see one
 *                       bad nibble in its data (the checksum fails)
 *     --disk2-miss T S  the address field of sector S of track T is never there
 *     --disk2-data LO HI  the code from LO to HI is the one that reads data fields:
 *                       the tries the DISK2 line counts, and the bad nibble of
 *                       --disk2-noise, are the passes it reads (without this
 *                       every read of a nibble is a try)
 *     --halt ADDR       stop when PC reaches ADDR
 *     --slot N          the SmartPort card (CARDROM) is in slot N, 1-7 (A2-934; default
 *                       7): its ROM at $CN00, its I/O at $C080 + 16 * N, the boot
 *                       entered with X = 16 * N. Build the card with
 *                       scripts/build-sp-card.sh N
 *     --w5100 SLOT [MR AR]  a Uthernet II in SLOT: a WIZnet W5100 behind four registers,
 *                       $C084+16*SLOT mode (MR), address high and low (IDM_AR0/1) and the
 *                       data port (IDM_DR), with RTR = $07D0 and RCR = $08 as after a
 *                       reset; MR and AR start as given (hex), to see them put back
 *     --echo-io SLOT    a card in SLOT that is not a W5100: its four registers at +4 to +7
 *                       read back the last byte written to each
 *     --ff-io SLOT      a slot whose I/O reads $FF (a floating bus)
 *                       The IO line after STATE gives the writes each slot's +4 to +7 saw,
 *                       and the W5100's mode and address at the end
 *     --poison ADDR LEN fill main memory with $00 when the first keys are
 *                       typed: code that was meant to be discarded
 *     --dump FILE       write main $0000-$BFFF there when stopping
 *     --bank N FILE     write aux bank N $0000-$BFFF there when stopping
 *     --dumplc FILE     write main's Language Card $E000-$FFFF there when stopping
 *     --save FILE       write the disk there when stopping
 *     --mli             print every ProDOS-style call made through $BF00
 *     --sys             print every delete a user program asks of the kernel
 *                       at $FF00 (SYS_XUNLINK $25, DESTROY $C1), as
 *                       "SYS cycles bank cmd parm0 path"
 *     --watch ADDR      print writes to that language-card address
 *     --on +N KEYS      type KEYS N cycles after the last keys were read
 *     --bench-prompt TEXT   for host benchmarks: print "EVENT prompt N cycles=C"
 *                       (flushed) whenever TEXT becomes the exact content of
 *                       the bottom-most non-empty screen row (a clean prompt
 *                       transition, after not being one on the previous sample)
 *     --bench-on-prompt KEYS  (repeatable) type KEYS at each new prompt event;
 *                       up to 16 commands can be queued for warm benchmarks
 *     --bench-prompts N  stop after N prompt events (N >= 1)
 *     --blocks FILE     log each block the card reads or writes, after the
 *                       last keys were read ("r 1234")
 *     --block-cycles N  charge N cycles to each card call (it is instant
 *                       otherwise); the STATE line adds them up as card=
 *     --profile FILE    cycles spent at each PC after the last keys were read,
 *                       as "context pc cycles": k kernel, v VFS bank, u user
 *     --count NAME=C:ADDR   A2-2118 work counter: how many instructions start
 *                       at ADDR in context C (k/v/u, as --profile) after the
 *                       last keys were read; printed as "COUNT NAME n".  Put
 *                       ADDR on a routine's first instruction to count calls.
 *     --count-a NAME=C:ADDR the same, plus a histogram of A at that point
 *                       ("COUNTA NAME $AA n"): LLVM-MOS passes the first
 *                       8-bit argument in A, so on pd_call this is the MLI
 *                       command of every VFS call.  NAME=C:ADDR@MEM
 *                       histograms main-memory byte MEM instead of A (the
 *                       VFS mailbox command at $BF10 on bank59_entry).
 *                       Up to 32 counters.
 *
 * The STATE line also gives typed= the cycle the last keys were consumed and
 * the SmartPort blocks read and written since then (the card here is instant:
 * count real disk time from these).  kext= reports main zero page $55, the
 * placement plane's dedicated kernel-bank byte published by jump_kernel
 * (A2-4230: banks-4 at 9+ banks, $FF below).
 *     --trap ADDR       after $A800, stop when PC gets there and print how
 *     --trap-sp VAL     likewise when the kernel's stack drops below $01VAL
 *
 * CARDROM is the slot 7 card at $C700. Two kinds work: os/maux/a2boot/test/
 * fakesp.S (read only, sectors preloaded where it looks) and os/maux/direct/
 * test/sp.S, which stores a command and then its parameter-list address to
 * $C0F0-$C0F2 to get SmartPort STATUS/READ/WRITE here (result at $C0F3).
 * Prints the machine state, the boot-info block and the screen. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <termios.h>
#include <unistd.h>

#include "vrEmu6502.h"

static uint8_t mainm[65536], auxm[128][65536];
static int banks = 64, bank;
static bool ramrd, ramwrt, altzp, store80, page2, col80, lcread, lcbank2 = true;
/* A2-4147: $C01A RDTEXT / $C01B RDMIXED bit 7 status.  mshwrap's
 * graphics guard reads $C01A; an unmodeled read returned 0 (graphics)
 * in text mode and suppressed the crtidle-sim blank phase. */
static bool textmode = true, mixed;
static uint8_t lc[0x4000];
static uint8_t auxlc[128][0x4000];          /* ALTZP: each bank has its own */
static int keys[256], khead, ktail, strobe_clear = 1;
static const char *stale_text;
static int stale_key;
static uint8_t latch;
static int stuck = -1;
static unsigned long long cycles;
static uint8_t volume[16 * 1024 * 1024];    /* the card's disk */
static long volume_len;
static uint8_t *unit2;
static long unit2_len;
static int unit2_rw;                    /* --unit2-rw: A2-1294 */
static const char *unit2_save;
/* the W5100's socket 1 (--net1): registers $05xx, TX ring $4800, RX ring $6800 */
static int net1_fd = -1;
static struct sockaddr_in net1_peer;
static bool net1_known;
/* --net/--bridge/--ssc-pty (A2-944, ported by A2-2023): socket 0 as a real loopback
 * UDP socket, stdin control channel, SSC far end a pty. */
static int net_fd = -1;
static struct sockaddr_in net_peer;
static unsigned net_wait_ms = 300;
static bool bridge, net_ctl, quit_req, ctl_eof;
static int ssc_fd = -1;
static unsigned bridge_resets;
/* --bench-prompt/--bench-on-prompt/--bench-prompts: host benchmark
 * prompt boundary detection (A2-2976). */
static const char *bench_prompt;
static const char *bench_on_prompt[16];
static int bench_nonp, bench_prompt_next, bench_prompt_count;
static int bench_prompt_limit;
static bool bench_prompt_dirty;
static bool bench_prompt_clean;
static unsigned net_tx, net_rx, net_lost_tx, net_lost_rx, net_corrupted, net_spoofed, net_dups;
static int drop_tx[16], n_drop_tx, drop_rx[16], n_drop_rx, corrupt_rx[16], n_corrupt_rx,
           spoof_rx[16], n_spoof_rx, dup_rx[16], n_dup_rx, spoof_port_rx[16], n_spoof_port_rx;
static unsigned ctl_rx, ctl_tx, ctl_lost_rx, ctl_lost_tx, ctl_bad_rx, ctl_bad_tx, ctl_dups;
static int cf_drop_rx[16], n_cf_drop_rx, cf_corrupt_rx[16], n_cf_corrupt_rx, cf_dup_rx[16], n_cf_dup_rx,
           cf_drop_tx[16], n_cf_drop_tx, cf_corrupt_tx[16], n_cf_corrupt_tx;
static uint8_t net_srv_ip[4];
static unsigned net_srv_port;
static bool net_srv_known;
static unsigned ssc_rx_n, ssc_tx_n;
static int sscf_drop_rx[16], n_sscf_drop_rx, sscf_corrupt_rx[16], n_sscf_corrupt_rx,
           sscf_drop_tx[16], n_sscf_drop_tx, sscf_corrupt_tx[16], n_sscf_corrupt_tx;
static bool listed(const int *l, int n, unsigned k)
{
    while (n--)
        if ((unsigned)l[n] == k)
            return true;
    return false;
}
static uint8_t sp_cmd, sp_lo, sp_err;
static bool lcwrite;
static int prewrite;

static bool mockingboard;
static uint8_t via_latch_lo, via_latch_hi, via_ier, via_ifr;
static uint32_t via_period, via_count;
#define HIST 4096
static long watch = -1;
static unsigned long sp_reads, sp_writes;
static uint32_t prof[3][65536];
/* A2-2118: work counters (--count / --count-a). ctr_at holds counter index+1
 * for a (context, PC); 0 = none. */
#define NCTR 32
static uint8_t ctr_at[3][65536];
static struct {
    char name[40];
    int hist, mem;      /* mem >= 0: histogram main memory[mem], not A */
    unsigned long long n, h[256];
} ctrs[NCTR];
static int nctr;

static int add_counter(const char *spec, int hist)
{
    const char *eq = strchr(spec, '='), *colon;
    int c;
    unsigned long a;
    char *end;

    if (!eq || nctr >= NCTR || (size_t)(eq - spec) >= sizeof ctrs[0].name)
        return -1;
    colon = eq + 1;
    c = colon[0] == 'k' ? 0 : colon[0] == 'v' ? 1 : colon[0] == 'u' ? 2 : -1;
    if (c < 0 || colon[1] != ':')
        return -1;
    a = strtoul(colon + 2, &end, 16);
    ctrs[nctr].mem = -1;
    if (hist && *end == '@') {
        unsigned long m = strtoul(end + 1, &end, 16);

        if (m > 0xFFFF)
            return -1;
        ctrs[nctr].mem = (int)m;
    }
    if (*end || a > 0xFFFF || ctr_at[c][a])
        return -1;
    memcpy(ctrs[nctr].name, spec, (size_t)(eq - spec));
    ctrs[nctr].hist = hist;
    ctr_at[c][a] = (uint8_t)(++nctr);
    return 0;
}
static int trap_sp;
static FILE *ssc;
static FILE *blklog;                    /* --blocks FILE: "r|w block" per card call */
static unsigned long block_cycles;      /* --block-cycles N: what a card call costs */
static unsigned long long card_cycles;  /* ... added up, not run */
static uint8_t ssc_cmd, ssc_ctl;
/* Optional 6551 model. A character already shifting finishes after RTS
 * changes. A STATUS read clears the IRQ latch, DATA empties the receiver. */
#define SSC_CHAR_9600 1063u        /* 10 bits at 1.020484 MHz */
#define SSC_CHAR_19200 532u
#define SSC_CHAR ((ssc_ctl & 15) == 15 ? SSC_CHAR_19200 : SSC_CHAR_9600)
static FILE *wire;
static unsigned long long start_rx, end_rx, tx_ready, tx_end;
static unsigned delay_rx, arrived, taken, overruns, holds;
static bool rx_full, rx_irq, rx_over, wire_done;
static bool ssc_noirq;
/* --ssc-txc: bit 3 of the COMMAND register (set in $09, clear in $01) is the
 * transmitter enable/RTS. A clear bit with a character pending aborts the
 * transfer: the MAME card then never raises TDRE again (A2-1141). */
static bool ssc_txc, ssc_tx_en = true, ssc_tx_stalled;
/* --bulk-irq injects one in-flight SSC byte per transfer direction at the
 * first mapped cycle, and makes a timer tick pending at the same time. */
static bool bulk_irq, bulk_armed;
static unsigned bulk_case;
static unsigned long bulk_serviced;
static unsigned long long bulk_at, bulk_vector;
static unsigned ssc_inflight = 1, ssc_extra, unwatched;
static unsigned long long watched_at, low_since;
static unsigned ssc_resume;
static uint8_t rx_byte;
static uint8_t sscq[256];               /* --ssc-in: what the receiver holds */
static int ssc_in_fd = -1;              /* --ssc-fd: where more of it comes from */
static int peer_fd = -1;                /* --ssc-peer */
static uint8_t peerq[8192];
static unsigned peer_head, peer_tail;
static FILE *tapf;                      /* --ssc-tap */

/* is there a byte from the live peer? (looked for without waiting) */
static bool peer_ready(void)
{
    static unsigned long long looked;

    if (peer_head == peer_tail && cycles - looked >= 500) {
        ssize_t n = recv(peer_fd, peerq, sizeof peerq, MSG_DONTWAIT);

        looked = cycles;
        if (n > 0) {
            peer_head = 0;
            peer_tail = (unsigned)n;
        }
    }
    return peer_head != peer_tail;
}
static unsigned sscqh, sscqt;
static bool dcd_lost;

/* a No-Slot Clock, the DS1216E under the CD ROM (--nsc, A2-929) */
static bool nsc_on, nsc_12h;
static uint8_t nsc_reg[8];
static int nsc_pos;                     /* 0-63 pattern bits matched, 64-127 data bits out */
static bool nsc_dead;                   /* a pattern bit missed: dead until a reset */
static unsigned nsc_resets, nsc_pattern, nsc_data, nsc_open, nsc_miss;
static bool slotc3rom, intcxrom;        /* $C00A/$C00B and $C006/$C007 */

/* the card in --slot, and slot I/O of other cards (A2-934) */
static int spslot = 7;
static int w5_slot, echo_slot, ff_slot;                 /* 0: none */
static uint8_t w5_mr, w5_ar0, w5_ar1, w5_mem[0x8000], echo_reg[4];
static unsigned w5_reads, w5_writes, io_w47[8];         /* writes to +4..+7, by slot */
/* an A2CoGS in SLOT (--cogs, A2-949): its sixteen registers, a frame parser and a few replies
 * from the Technical Reference. --cogs-events puts a WIFI_STATE event ahead of every reply.
 * Opcode $30 answers with the payload it was sent (a stand-in for a round trip, not SHA-256).
 * The slot ROM holds only the SmartPort signature a2boot reads. */
static int cogs_slot;
static bool cogs_events;
static uint8_t cogs_rx[65536], cogs_tx[4200], cogs_hi, cogs_sync;
static unsigned cogs_head, cogs_tail, cogs_txn, cogs_pops, cogs_empty, cogs_pushes, cogs_ctrl;
/* a Disk II in slot 6 with a drive (--disk2, A2-932) */
static bool d2_on;
static uint8_t d2_nib[35][6656];
static int d2_ht;                       /* the head, in half-tracks: track 2 is 4 */
static unsigned d2_phase;               /* energized phases, bit mask */
static bool d2_motor, d2_q7;
static long d2_last = -1;               /* the nibble last given to the CPU */
static unsigned long long d2_phase_at;  /* when a phase was last turned on */
static unsigned d2_steps, d2_min_gap = ~0u, d2_trace_n;
static int d2_trace[48];
static unsigned d2_attempts[35][16];
static int d2_noise_t = -1, d2_noise_s, d2_noise_n, d2_miss_t = -1, d2_miss_s;
static long d2_data_lo = -1, d2_data_hi = -1;
#define D2_TRACK    6656
#define D2_SEC0     20                  /* the first address field */
#define D2_SECLEN   388                 /* address field, gap, data field, gap */
static uint8_t via_read(uint16_t a);
static void via_write(uint16_t a, uint8_t v);
static VrEmu6502 *cpu;

static uint8_t *lccell(uint16_t a)
{
    uint8_t *card = altzp && banks > 0 ? auxlc[bank % banks] : lc;

    return &card[(a - 0xD000) + (a < 0xE000 && !lcbank2 ? 0x3000 : 0)];
}

static uint8_t *cell(uint16_t a, bool writing)
{
    bool aux;

    if (a < 0x200)
        aux = altzp;
    else if (store80 && a >= 0x400 && a < 0x800)
        aux = page2;
    else
        aux = writing ? ramwrt : ramrd;
    /* fakesp "reads aux" to fetch a sector: that is the disk, whatever
     * RamWorks this machine has */
    if (aux && !writing && a >= 0x4000 && bank >= 2) {
        uint16_t pc = vrEmu6502GetPC(cpu);

        if (pc >= 0xC000 + spslot * 0x100u && pc < 0xC000 + spslot * 0x100u + 0x300u)
            return &volume[((long)(bank - 2) * 0x8000 + a - 0x4000) %
                           (long)sizeof volume];
    }
    return aux && banks > 0 ? &auxm[bank % banks][a] : &mainm[a];
}

static void idle_check(void);
static uint8_t switches(uint16_t a)
{
    if (a == 0xC000) {
        if (strobe_clear && khead != ktail) {
            latch = (uint8_t)(keys[khead++ % 256] | 0x80);
            strobe_clear = 0;
        }
        return latch;
    }
    if (a == 0xC010) {
        latch &= 0x7F;
        strobe_clear = 1;
        return 0;
    }
    if (a >= 0xC011 && a <= 0xC01F && a != 0xC019) {  /* status: bit 7 */
        switch (a) {
        case 0xC011: return lcbank2 << 7;
        case 0xC012: return lcread << 7;
        case 0xC013: return ramrd << 7;
        case 0xC015: return intcxrom << 7;
        case 0xC017: return slotc3rom << 7;
        case 0xC014: return ramwrt << 7;
        case 0xC016: return altzp << 7;
        case 0xC018: return store80 << 7;
        case 0xC01A: return textmode << 7;
        case 0xC01B: return mixed << 7;
        case 0xC01C: return page2 << 7;
        case 0xC01F: return col80 << 7;
        default: return 0;
        }
    }
    if (a == 0xC019)    /* a 60 Hz frame; low during the blanking quarter */
        return cycles % 17030 < 12480 ? 0x80 : 0;
    if (a >= 0xC080 && a <= 0xC08F) {
        lcbank2 = !(a & 8);
        lcread = (a & 3) == 0 || (a & 3) == 3;
        /* write enable: two reads of an odd address; an even one stops it */
        if (!(a & 1))
            lcwrite = false, prewrite = 0;
        else if (prewrite)
            lcwrite = true;
        else
            prewrite = 1;
    }
    if (a == 0xC083 + 16 * (unsigned)spslot)
        return sp_err;
    if ((ssc || ssc_fd >= 0) && a == 0xC0A9) { /* transmitter empty; a byte in; no carrier */
        if (ssc_fd >= 0 && sscqh == sscqt)
            idle_check();
        return (uint8_t)(0x10 | (sscqh != sscqt ? 0x08 : 0) |
                         (dcd_lost ? 0x20 : 0));
    }
    return 0;
}

static uint8_t nsc_read(uint16_t a, uint8_t rom)
{
    static const uint8_t pat[8] = { 0xC5, 0x3A, 0xA3, 0x5C, 0xC5, 0x3A, 0xA3, 0x5C };

    if (!(vrEmu6502GetStatus(cpu) & FlagI))
        nsc_open++;                     /* the sequence ran with interrupts open */
    if (a & 4) {                        /* A2 high: reset the pointer */
        nsc_resets++;
        nsc_pos = 0;
        nsc_dead = false;
        return rom;
    }
    if (nsc_dead || nsc_pos >= 128)
        return rom;
    if (nsc_pos < 64) {                 /* pattern: A0 is the bit */
        nsc_pattern++;
        if ((a & 1) != ((pat[nsc_pos >> 3] >> (nsc_pos & 7)) & 1)) {
            nsc_dead = true;
            nsc_miss++;
            return rom;
        }
        nsc_pos++;
        return rom;
    } else {                            /* data: D0 */
        int i = nsc_pos++ - 64;

        nsc_data++;
        return (uint8_t)((rom & 0xFE) | ((nsc_reg[i >> 3] >> (i & 7)) & 1));
    }
}

static uint8_t d2_latch(void)
{
    long idx = (long)(cycles / 32);
    unsigned t = (unsigned)(d2_ht / 2), off = (unsigned)(idx % D2_TRACK), k;
    uint8_t n;

    if (!d2_motor || (d2_ht & 1) || t >= 35)
        return 0;                       /* nothing under the head */
    n = d2_nib[t][off];
    for (k = 0; k < 16; k++) {
        unsigned at = D2_SEC0 + D2_SECLEN * k;

        if (off == at + 14 + 5 + 3 && idx != d2_last && (d2_data_lo < 0 ||
            ((long)vrEmu6502GetCurrentOpcodeAddr(cpu) >= d2_data_lo &&
             (long)vrEmu6502GetCurrentOpcodeAddr(cpu) < d2_data_hi)))
            d2_attempts[t][k]++;        /* the first nibble of its data */
        if ((int)t == d2_miss_t && (int)k == d2_miss_s && off == at)
            n ^= 0x20;                  /* D5 is not D5 */
        if ((int)t == d2_noise_t && (int)k == d2_noise_s &&
            off == at + 14 + 5 + 3 + 100 && (int)d2_attempts[t][k] <= d2_noise_n)
            n ^= 0x01;
    }
    if (idx == d2_last)
        return (uint8_t)(n & 0x7F);     /* read already: bit 7 is clear until the next */
    d2_last = idx;
    return n;
}

static void d2_phase_on(unsigned p)
{
    int dir = 0;

    if (d2_phase_at && cycles - d2_phase_at < d2_min_gap)
        d2_min_gap = (unsigned)(cycles - d2_phase_at);
    d2_phase_at = cycles;
    d2_phase |= 1u << p;
    if (d2_phase & (1u << ((d2_ht + 1) & 3)))
        dir++;
    if (d2_phase & (1u << ((d2_ht + 3) & 3)))
        dir--;
    if (dir && d2_ht + dir >= 0 && d2_ht + dir < 70) {
        d2_ht += dir;
        d2_steps++;
        if (d2_trace_n < 48)
            d2_trace[d2_trace_n++] = d2_ht;
    }
}

static uint8_t d2_io(uint16_t a)
{
    unsigned r = a & 15;

    if (r < 8) {
        if (r & 1)
            d2_phase_on(r >> 1);
        else
            d2_phase &= ~(1u << (r >> 1));
        return 0;
    }
    switch (r) {
    case 8:  d2_motor = false; break;
    case 9:  d2_motor = true; break;
    case 12: return d2_q7 ? 0 : d2_latch();
    case 14: d2_q7 = false; break;
    case 15: d2_q7 = true; break;
    default: break;
    }
    return 0;
}

/* --w5100-net [N]: sockets behind the W5100's registers (A2-982). The destination port picks
 * the peer: 1 refuses, 2 never answers, 3 acknowledges a send 300 ms late, 7 echoes, 9 takes
 * everything and sums it, 19 sends N bytes (16384) and closes; any other accepts and says
 * nothing. The network is far faster than the CPU: what fits the ring is there.
 *
 * --w5100-clients N (A2-986): clients for sockets in LISTEN, 100 ms after they get there.
 * Port 7777: N of them; 7778: one, whose first handshake fails; 7779: one that sends and
 * closes at once. Client k (counted over all ports) sends 40 + 10 * (k % 8) bytes of
 * k * 31 + i * 7, takes its echo, checks it and closes.
 *
 * --w5100-http PORT REQUEST RESPONSE (A2-989, up to 16): a client for a socket in LISTEN
 * on PORT. It sends the file REQUEST (empty: it says nothing) and writes what comes back to
 * RESPONSE until the server closes. --w5100-hangup PORT REQUEST sends and closes at once.
 * --w5100-slow PORT REQUEST RESPONSE is a client that acknowledges 100 ms late.
 * --w5100-serve PORT FILE LOG, --w5100-greet PORT FILE, --w5100-echo PORT (A2-992, up to 8)
 * are peers for sockets that CONNECT to PORT: serve sends FILE once a blank line has come
 * (what came goes to LOG) and closes; greet sends FILE at once and closes; echo returns
 * what it gets, and stops acknowledging while 4 KiB of it is still to go back, as a TCP
 * window does. A W5PEER line each: connect and close cycles, bytes received.
 * Clients of one port arrive in the order given. A W5HTTP line each gives the cycles of
 * its connection, first byte back and close.
 *
 * --w5100-type PORT KEYS RESPONSE [GAP_MS] (A2-2444): an interactive telnet typist. It
 * waits for the server's prompt ("$ " or "# " last out), then sends KEYS one byte at a
 * time, each GAP_MS (default 150) after the server's output has gone quiet; after a CR it
 * waits for the next prompt (30 s, else a timeout). A key's latency is
 * the cycles from the byte entering the socket's ring to the server's next SEND (its
 * echo); a key with no output in 5 s is a timeout (T). Control bytes in KEYS: 0x00 = stay
 * quiet 10 s first (idle backoff), 0x01..0x02 brackets a burst sent at once (typeahead;
 * not timed), 0xFE = send the next key without waiting for a prompt (a ^C into a running
 * job), 0xFF = hang up (FIN) there. A CR goes as CR NUL, as a telnet client sends it. A W5TYPE line each: keys, timeouts, the
 * latencies. A2-3767 adds W5CMD (each CR->prompt command RTT as start:cycles, T on
 * timeout) and W5KEY (each timed key's send cycle and echo latency);
 * --w5100-prompt-timeout SEC changes the 30 s prompt wait (default 30). */
static bool w5_net;
static unsigned long long w5_prompt_timeout = 30ull * 1020484ull; /* A2-3767 */
static unsigned long w5_src_len = 16384, w5_src_total;
static struct w5http {
    uint16_t port;
    const char *request;
    FILE *response;
    bool hangup, started;
    unsigned long ack;          /* cycles before what it is sent is acknowledged */
    unsigned long long connected, first, closed;
    unsigned long bytes;
    bool typist, waiting, hung, prompted;   /* --w5100-type (A2-2444) */
    uint8_t tail[2];                        /* the last two bytes out */
    unsigned long long asked_at;            /* a CR went: waiting for the prompt */
    uint8_t *keys;
    size_t nkeys, kpos;
    unsigned long gap;
    unsigned long long sent_at, quiet_at, last_out;
    unsigned nlat, timeouts, bursts;
    unsigned long lat[1024];
    /* A2-3767: command (CR -> prompt) and paired key-send/echo timeline. */
    unsigned long long cmd_at;              /* CR sent, prompt not yet back */
    unsigned ncmd, cmd_timeouts;
    unsigned long cmd_lat[1024];
    unsigned long long cmd_start[1024];
    unsigned long long key_at[1024];
    unsigned nkey_at;
} w5_http[16];
static unsigned w5_nhttp;
static struct w5peer {
    uint16_t port;
    char kind;                  /* 's'erve, 'g'reet, 'e'cho */
    const char *path;
    FILE *log;
    uint8_t *data;
    size_t len;
    unsigned long long connected, closed;
    unsigned long received;
    unsigned uses;
} w5_peers[8];
static unsigned w5_npeers;
static struct w5sock {
    uint16_t rx_wr, tx_ack, tx_sent, dport;
    unsigned long long connect_at, close_at, ack_at, data_at;
    unsigned long src_left, src_pos, sunk;
    unsigned sum, opens, fins, recvs, sends;
    uint8_t q[8192];
    unsigned qh, qt;
    int client;                 /* 1 + the client on this socket, 0 = none */
    struct w5http *http;
    struct w5peer *peer;
    size_t sent;                /* of the peer's file */
    bool sending;
    unsigned end_seen;          /* how much of CR LF CR LF the request has shown */
    unsigned got, wrong;
    bool leaves;
    unsigned long long client_at, client_close_at;
} w5s[4];
static unsigned w5_clients[3], w5_next_client, w5_served;   /* left for 7777, 7778, 7779 */
static bool w5_failed_one;

#define W5R(n, r)  (0x400 + 0x100 * (n) + (r))
static uint16_t w5_get16(unsigned at) { return (uint16_t)(w5_mem[at] << 8 | w5_mem[at + 1]); }
static void w5_put16(unsigned at, uint16_t v) { w5_mem[at] = (uint8_t)(v >> 8); w5_mem[at + 1] = (uint8_t)v; }

static void w5_sizes(int n)
{
    w5_put16(W5R(n, 0x26), (uint16_t)(w5s[n].rx_wr - w5_get16(W5R(n, 0x28))));
    w5_put16(W5R(n, 0x20), (uint16_t)(2048 - (uint16_t)(w5_get16(W5R(n, 0x24)) - w5s[n].tx_ack)));
}

static void w5_rx(int n, uint8_t v) { w5_mem[0x6000 + 0x800 * n + (w5s[n].rx_wr++ & 2047)] = v; }
static unsigned w5_room(int n) { return 2048u - (uint16_t)(w5s[n].rx_wr - w5_get16(W5R(n, 0x28))); }

static unsigned *w5_waiting(uint16_t port)
{
    return port >= 7777 && port <= 7779 && w5_clients[port - 7777] ? &w5_clients[port - 7777] : 0;
}

static struct w5http *w5_next_http(uint16_t port)
{
    unsigned i;
    for (i = 0; i < w5_nhttp; i++)
        if (w5_http[i].port == port && !w5_http[i].started)
            return &w5_http[i];
    return 0;
}

static void w5_peer_gone(int n)
{
    if (w5s[n].peer && !w5s[n].peer->closed)
        w5s[n].peer->closed = cycles;
}

/* a CONNECT has been answered: is there a peer for the port? */
static void w5_meet(int n)
{
    struct w5sock *s = &w5s[n];
    unsigned i;

    s->peer = 0;
    for (i = 0; i < w5_npeers; i++)
        if (w5_peers[i].port == s->dport) {
            s->peer = &w5_peers[i];
            s->peer->connected = cycles;
            s->peer->closed = 0;
            s->peer->uses++;
            s->sent = 0;
            s->end_seen = 0;
            s->sending = s->peer->kind == 'g';
        }
}

/* a byte from the program to its peer */
static void w5_to_peer(int n, uint8_t v)
{
    struct w5sock *s = &w5s[n];

    s->peer->received++;
    if (s->peer->kind == 'e') {
        s->q[s->qt++ % sizeof s->q] = v;
    } else if (s->peer->kind == 's') {
        static const char blank[] = "\r\n\r\n";
        if (s->peer->log)
            fputc(v, s->peer->log);
        s->end_seen = v == blank[s->end_seen] ? s->end_seen + 1 : v == '\r';
        if (s->end_seen == 4)
            s->sending = true;
    }
}

static void w5_http_gone(int n)
{
    if (w5s[n].http && !w5s[n].http->closed)
        w5s[n].http->closed = cycles;
}

static unsigned w5_len(unsigned k) { return 40 + 10 * (k % 8); }

/* the client's SYN reaches the socket listening on port */
static void w5_arrive(int n, uint16_t port)
{
    struct w5sock *s = &w5s[n];
    unsigned *left = w5_waiting(port), k, i;
    struct w5http *h = w5_next_http(port);

    if (h) {
        FILE *f = fopen(h->request, "rb");
        int c;

        h->started = true;
        h->connected = cycles;
        if (h->typist) {                /* paced by w5_type(), after the prompt */
            h->asked_at = cycles;       /* the first prompt, too */
            w5_mem[W5R(n, 3)] = 0x17;
            w5_mem[W5R(n, 2)] |= 0x01;
            s->http = h;
            s->client = 0;
            s->dport = 0;
            s->leaves = false;
            return;
        }
        w5_mem[W5R(n, 3)] = 0x17;
        w5_mem[W5R(n, 2)] |= 0x01;
        s->http = h;
        s->client = 0;
        s->dport = 0;
        s->leaves = h->hangup;
        while (f && (c = fgetc(f)) != EOF)
            s->q[s->qt++ % sizeof s->q] = (uint8_t)c;
        if (f)
            fclose(f);
        return;
    }
    if (!left)
        return;
    if (port == 7778 && !w5_failed_one) {       /* reset in the handshake */
        w5_failed_one = true;
        w5_mem[W5R(n, 3)] = 0;
        return;
    }
    (*left)--;
    k = w5_next_client++;
    w5_mem[W5R(n, 3)] = 0x17;
    w5_mem[W5R(n, 2)] |= 0x01;
    s->client = (int)k + 1;
    s->got = s->wrong = 0;
    s->dport = 0;
    s->leaves = port == 7779;
    for (i = 0; i < w5_len(k); i++)
        s->q[s->qt++ % sizeof s->q] = (uint8_t)(k * 31 + i * 7);
}

static void w5_net0_send(const uint8_t *buf, size_t n);
static void w5_command(int n, uint8_t cmd)
{
    struct w5sock *s = &w5s[n];
    uint8_t *sr = &w5_mem[W5R(n, 3)];
    int udp = (w5_mem[W5R(n, 0)] & 15) == 2;

    switch (cmd) {
    case 0x01:                                          /* OPEN */
        *sr = udp ? 0x22 : (w5_mem[W5R(n, 0)] & 15) == 1 ? 0x13 : 0;
        s->rx_wr = s->tx_ack = s->tx_sent = 0;
        w5_put16(W5R(n, 0x22), 0); w5_put16(W5R(n, 0x24), 0); w5_put16(W5R(n, 0x28), 0);
        w5_mem[W5R(n, 2)] = 0;
        s->qh = s->qt = 0; s->src_left = 0; s->connect_at = s->close_at = s->ack_at = 0;
        s->client = 0; s->leaves = false; s->client_at = s->client_close_at = 0;
        w5_http_gone(n);
        s->http = 0;
        w5_peer_gone(n);
        s->peer = 0;
        s->dport = w5_get16(W5R(n, 0x10));
        s->opens++;
        break;
    case 0x02:                                          /* LISTEN */
        if (*sr == 0x13)
            *sr = 0x14;
        break;
    case 0x04:                                          /* CONNECT */
        s->dport = w5_get16(W5R(n, 0x10));
        *sr = 0x15;
        s->connect_at = cycles + (s->dport == 2 ? 400000 : 20000);
        break;
    case 0x08:                                          /* DISCON: a FIN */
        if (*sr == 0x17 || *sr == 0x1C) {
            w5_http_gone(n);
            w5_peer_gone(n);
            s->fins++;
            *sr = 0x18;
            s->close_at = cycles + 5000;
        }
        break;
    case 0x10:                                          /* CLOSE */
        *sr = 0;
        s->connect_at = s->close_at = s->ack_at = 0;
        s->client = 0; s->client_at = s->client_close_at = 0;
        w5_http_gone(n);
        s->http = 0;
        w5_peer_gone(n);
        s->peer = 0;
        break;
    case 0x20: {                                        /* SEND */
        uint16_t end = w5_get16(W5R(n, 0x24)), at = s->tx_sent, len = (uint16_t)(end - at), i;
        uint8_t out1[2048];
        bool net1 = n == 1 && net1_fd >= 0 && net1_known && len <= sizeof out1;
        bool net0 = n == 0 && net_fd >= 0 && len <= sizeof out1;

        if (net1)
            for (i = 0; i < len; i++)
                out1[i] = w5_mem[0x4800 + ((at + i) & 2047)];
        if (net0)
            for (i = 0; i < len; i++)
                out1[i] = w5_mem[0x4000 + ((at + i) & 2047)];
        if (udp) {
            s->dport = w5_get16(W5R(n, 0x10));
            if (s->dport == 7 && w5_room(n) >= 8u + len) {
                for (i = 0; i < 4; i++) w5_rx(n, w5_mem[W5R(n, 0x0C) + i]);
                w5_rx(n, 0); w5_rx(n, 7); w5_rx(n, (uint8_t)(len >> 8)); w5_rx(n, (uint8_t)len);
            }
        }
        for (i = 0; i < len; i++) {
            uint8_t v = w5_mem[0x4000 + 0x800 * n + ((at + i) & 2047)];
            if (net1 || net0) {
                /* collected above; sent after the loop */
            } else if (s->peer) {
                w5_to_peer(n, v);
            } else if (s->http) {
                if (!s->http->first)
                    s->http->first = cycles;
                if (s->http->typist) {
                    struct w5http *h = s->http;
                    if (h->waiting) {
                        h->waiting = false;
                        if (h->nlat < sizeof h->lat / sizeof h->lat[0])
                            h->lat[h->nlat++] = (unsigned long)(cycles - h->sent_at);
                    }
                    h->last_out = cycles;
                    h->tail[0] = h->tail[1];
                    h->tail[1] = v;
                    if (h->tail[1] == ' ' && (h->tail[0] == '$' || h->tail[0] == '#')) {
                        h->prompted = true;
                        if (h->cmd_at) {            /* command RTT: CR -> prompt */
                            if (h->ncmd < sizeof h->cmd_lat / sizeof h->cmd_lat[0]) {
                                h->cmd_start[h->ncmd] = h->cmd_at;
                                h->cmd_lat[h->ncmd] = (unsigned long)(cycles - h->cmd_at);
                                h->ncmd++;
                            }
                            h->cmd_at = 0;
                        }
                    }
                }
                s->http->bytes++;
                if (s->http->response)
                    fputc(v, s->http->response);
            } else if (s->client) {                     /* its echo */
                unsigned k = (unsigned)s->client - 1;
                if (v != (uint8_t)(k * 31 + s->got * 7))
                    s->wrong++;
                if (++s->got == w5_len(k) && !s->wrong) {
                    w5_served++;
                    s->client_close_at = cycles + 5000;
                }
            } else if (udp && s->dport == 7) w5_rx(n, v);
            else if (s->dport == 7) s->q[s->qt++ % sizeof s->q] = v;
            else { s->sunk++; s->sum += v; }
        }
        if (net1)
            (void)sendto(net1_fd, out1, len, 0, (struct sockaddr *)&net1_peer, sizeof net1_peer);
        if (net0)
            w5_net0_send(out1, len);
        s->tx_sent = end;
        s->sends++;
        /* A UDP send with no wire under it (no host socket, no peer/client/http
         * transport, not the port-7 loopback) never completes: on hardware the
         * W5100 stalls in ARP and the guest sees no SEND_OK (A2-2168). */
        if (!(udp && !net1 && !net0 && !s->peer && !s->http && !s->client && s->dport != 7))
            s->ack_at = cycles + (s->http ? s->http->ack : s->dport == 3 ? 300000 : 200);
        break;
    }
    case 0x40:                                          /* RECV */
        s->recvs++;
        break;
    }
    w5_sizes(n);
}

/* socket 1 (--net1, A2-958): a datagram that fits the 2 KiB ring goes in behind its
 * UDP header; else it is lost. Answers whoever sent last. */
static void pump_udp1(void)
{
    uint8_t in[2048];
    struct sockaddr_in from;
    socklen_t fl;
    ssize_t got;
    size_t i;

    while (net1_fd >= 0) {
        uint8_t hdr[8] = { 10, 42, 0, 1 };

        fl = sizeof from;
        got = recvfrom(net1_fd, in, sizeof in, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
        if (got < 0)
            break;
        if (w5_mem[W5R(1, 3)] != 0x22 || (size_t)got + 8 > (size_t)w5_room(1))
            continue;
        net1_peer = from;
        net1_known = true;
        hdr[4] = (uint8_t)(ntohs(from.sin_port) >> 8);
        hdr[5] = (uint8_t)ntohs(from.sin_port);
        hdr[6] = (uint8_t)(got >> 8);
        hdr[7] = (uint8_t)got;
        for (i = 0; i < 8 + (size_t)got; i++)
            w5_rx(1, i < 8 ? hdr[i] : in[i - 8]);
        w5_mem[W5R(1, 2)] |= 0x04;
        w5_sizes(1);
    }
}

/* one datagram into socket 0's receive ring behind its UDP header, from SIP:SPORT */
static void w5_deliver_net(const uint8_t *d, size_t n, const uint8_t *sip, unsigned sport, bool server)
{
    uint8_t frame[8 + 2048];
    size_t i;
    bool again, corrupt;
    unsigned k, reps;

    if (n > 2048)
        n = 2048;
    if (server) {
        k = ++net_rx;
        again = listed(dup_rx, n_dup_rx, k);
        corrupt = listed(corrupt_rx, n_corrupt_rx, k);
        if (listed(drop_rx, n_drop_rx, k)) {
            net_lost_rx++;
            return;
        }
    } else {
        k = ++ctl_rx;
        again = listed(cf_dup_rx, n_cf_dup_rx, k);
        corrupt = listed(cf_corrupt_rx, n_cf_corrupt_rx, k);
        if (listed(cf_drop_rx, n_cf_drop_rx, k)) {
            ctl_lost_rx++;
            return;
        }
    }
    if (n + 8 > (size_t)w5_room(0))
        return;
    memcpy(frame, sip, 4);
    if (server && listed(spoof_rx, n_spoof_rx, k)) {
        static const uint8_t other[4] = { 10, 42, 0, 99 };

        memcpy(frame, other, 4);
        net_spoofed++;
    }
    frame[4] = (uint8_t)(sport >> 8);
    frame[5] = (uint8_t)sport;
    if (server && listed(spoof_port_rx, n_spoof_port_rx, k)) {
        frame[5]++;
        net_spoofed++;
    }
    frame[6] = (uint8_t)(n >> 8);
    frame[7] = (uint8_t)n;
    memcpy(frame + 8, d, n);
    if (corrupt) {
        frame[8 + n / 2] ^= 0x10;
        if (server)
            net_corrupted++;
        else
            ctl_bad_rx++;
    }
    reps = again && n + 8 <= (size_t)w5_room(0) / 2 ? 2 : 1;
    if (again && reps == 2) {
        if (server)
            net_dups++;
        else
            ctl_dups++;
    }
    for (unsigned r = 0; r < reps; r++)
        for (i = 0; i < 8 + n; i++)
            w5_rx(0, frame[i]);
    w5_mem[W5R(0, 2)] |= 0x04;              /* RECV */
    w5_sizes(0);
}

static void net_arrived(const uint8_t *d, size_t n, const struct sockaddr_in *from)
{
    static const uint8_t ctl_ip[4] = { 10, 42, 0, 77 };

    if (!net_ctl || from->sin_port == net_peer.sin_port) {
        if (net_srv_known)
            w5_deliver_net(d, n, net_srv_ip, net_srv_port, true);
        else
            w5_deliver_net(d, n, w5_mem + W5R(0, 0x0C), w5_get16(W5R(0, 0x10)), true);
    } else {
        w5_deliver_net(d, n, ctl_ip, ntohs(from->sin_port), false);
    }
}

static void pump_udp0(void)
{
    uint8_t in[2048];
    struct sockaddr_in from;
    socklen_t fl;
    ssize_t got;

    while (net_fd >= 0) {
        fl = sizeof from;
        got = recvfrom(net_fd, in, sizeof in, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
        if (got < 0)
            break;
        net_arrived(in, (size_t)got, &from);
    }
}

/* socket 0 SEND over the loopback: to the server (and wait for its answers, as the
 * branch harness did) or to the controller at the guest's destination port */
static void w5_net0_send(const uint8_t *buf, size_t n)
{
    struct sockaddr_in to;
    bool to_server, sent = false;
    unsigned dport = w5_get16(W5R(0, 0x10));
    size_t i;

    if (!net_srv_known) {
        memcpy(net_srv_ip, w5_mem + W5R(0, 0x0C), 4);
        net_srv_port = dport;
        net_srv_known = true;
    }
    to_server = !net_ctl || (!memcmp(net_srv_ip, w5_mem + W5R(0, 0x0C), 4) && net_srv_port == dport);
    if (to_server)
        net_tx++;
    if (net_fd < 0)
        return;
    if (!to_server) {
        unsigned k = ++ctl_tx;
        uint8_t out[2048];

        to = net_peer;
        to.sin_port = htons((uint16_t)dport);
        if (listed(cf_drop_tx, n_cf_drop_tx, k)) {
            ctl_lost_tx++;
        } else {
            memcpy(out, buf, n);
            if (listed(cf_corrupt_tx, n_cf_corrupt_tx, k) && n > 12) {
                out[n / 2] ^= 0x10;
                ctl_bad_tx++;
            }
            if (sendto(net_fd, out, n, 0, (struct sockaddr *)&to, sizeof to) < 0)
                ;
        }
        return;
    }
    if (listed(drop_tx, n_drop_tx, net_tx)) {
        net_lost_tx++;
    } else {
        sent = sendto(net_fd, buf, n, 0, (struct sockaddr *)&net_peer, sizeof net_peer) >= 0;
    }
    if (!sent)
        return;
    for (i = 0; ; i++) {
        struct pollfd pf = { net_fd, POLLIN, 0 };
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int r = poll(&pf, 1, i ? 20 : (int)net_wait_ms);
        ssize_t got;
        uint8_t in[2048];

        if (r <= 0)
            break;
        got = recvfrom(net_fd, in, sizeof in, 0, (struct sockaddr *)&from, &fl);
        if (got < 0) {
            if (errno == ECONNREFUSED)
                continue;
            break;
        }
        net_arrived(in, (size_t)got, &from);
    }
}

static void pump_ssc_pty(void)
{
    uint8_t b[512];
    ssize_t got;
    size_t i;

    while (ssc_fd >= 0 && (got = read(ssc_fd, b, sizeof b)) > 0)
        for (i = 0; i < (size_t)got; i++) {
            unsigned n = ++ssc_rx_n;
            uint8_t c = b[i];

            if (listed(sscf_drop_rx, n_sscf_drop_rx, n)) {
                continue;
            }
            if (listed(sscf_corrupt_rx, n_sscf_corrupt_rx, n))
                c ^= 0x20;
            if (sscqt - sscqh < 256)
                sscq[sscqt++ % 256] = c;
        }
}

static void do_reset_bridge(void)
{
    uint16_t to = 0xE000;

    bridge_resets++;
    ramrd = ramwrt = altzp = store80 = page2 = col80 = lcread = false;
    textmode = true;
    mixed = false;
    lcbank2 = true;
    if (mainm[0x3F4] == (uint8_t)(mainm[0x3F3] ^ 0xA5))
        to = (uint16_t)(mainm[0x3F2] | mainm[0x3F3] << 8);
    vrEmu6502SetPC(cpu, to);
}

static void arm_one(int *list, int *n, unsigned now, unsigned after)
{
    if (*n < 16)
        list[(*n)++] = (int)(now + after);
}

static void ctl_arm(const char *spec)
{
    char kind[32];
    unsigned after;

    if (sscanf(spec, "%31s %u", kind, &after) != 2 || !after)
        return;
    if (!strcmp(kind, "ctl-drop-rx"))
        arm_one(cf_drop_rx, &n_cf_drop_rx, ctl_rx, after);
    else if (!strcmp(kind, "ctl-corrupt-rx"))
        arm_one(cf_corrupt_rx, &n_cf_corrupt_rx, ctl_rx, after);
    else if (!strcmp(kind, "ctl-dup-rx"))
        arm_one(cf_dup_rx, &n_cf_dup_rx, ctl_rx, after);
    else if (!strcmp(kind, "ctl-drop-tx"))
        arm_one(cf_drop_tx, &n_cf_drop_tx, ctl_tx, after);
    else if (!strcmp(kind, "ctl-corrupt-tx"))
        arm_one(cf_corrupt_tx, &n_cf_corrupt_tx, ctl_tx, after);
    else if (!strcmp(kind, "ssc-drop-rx"))
        arm_one(sscf_drop_rx, &n_sscf_drop_rx, ssc_rx_n, after);
    else if (!strcmp(kind, "ssc-corrupt-rx"))
        arm_one(sscf_corrupt_rx, &n_sscf_corrupt_rx, ssc_rx_n, after);
    else if (!strcmp(kind, "ssc-drop-tx"))
        arm_one(sscf_drop_tx, &n_sscf_drop_tx, ssc_tx_n, after);
    else if (!strcmp(kind, "ssc-corrupt-tx"))
        arm_one(sscf_corrupt_tx, &n_sscf_corrupt_tx, ssc_tx_n, after);
}

static char ctl_line[64];
static size_t ctl_len;

static void ctl_pump(void)
{
    char buf[64];
    ssize_t got, i;

    if (!bridge || ctl_eof)
        return;
    for (;;) {
        got = read(0, buf, sizeof buf);
        if (got > 0) {
            for (i = 0; i < got; i++) {
                if (buf[i] == '\n') {
                    ctl_line[ctl_len] = 0;
                    if (!strcmp(ctl_line, "RESET"))
                        do_reset_bridge();
                    else if (!strcmp(ctl_line, "QUIT"))
                        quit_req = true;
                    else if (!strncmp(ctl_line, "ARM ", 4))
                        ctl_arm(ctl_line + 4);
                    ctl_len = 0;
                } else if (ctl_len < sizeof ctl_line - 1) {
                    ctl_line[ctl_len++] = buf[i];
                }
            }
            continue;
        }
        if (got == 0) {
            ctl_eof = true;
            quit_req = true;
        }
        break;
    }
}

static unsigned idle_polls;

/* The program has polled an empty receiver a few hundred times: wait for the host
 * (a datagram, a byte on the pty, a line on standard input) instead of running on,
 * so guest poll-counted quiet periods track wall time (A2-944, ported A2-2023). */
static void idle_check(void)
{
    struct pollfd pf[4];
    int n = 0;

    if (!bridge || ++idle_polls < 300)
        return;
    idle_polls = 0;
    if (quit_req)
        return;
    if (net_fd >= 0)
        pf[n++] = (struct pollfd){ net_fd, POLLIN, 0 };
    if (net1_fd >= 0)
        pf[n++] = (struct pollfd){ net1_fd, POLLIN, 0 };
    if (ssc_fd >= 0)
        pf[n++] = (struct pollfd){ ssc_fd, POLLIN, 0 };
    if (!ctl_eof)
        pf[n++] = (struct pollfd){ 0, POLLIN, 0 };
    if (!n)
        return;
    {
        struct timespec t0, t1;
        long us;

        clock_gettime(CLOCK_MONOTONIC, &t0);
        poll(pf, (nfds_t)n, 20);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        us = (t1.tv_sec - t0.tv_sec) * 1000000L + (t1.tv_nsec - t0.tv_nsec) / 1000;
        if (us > 0)
            cycles += (unsigned long long)us;
    }
    pump_udp0();
    pump_udp1();
    pump_ssc_pty();
    ctl_pump();
}

/* the typist on socket n sends its next key once the server has gone quiet */
static void w5_type(int n)
{
    struct w5sock *s = &w5s[n];
    struct w5http *h = s->http;
    uint8_t *sr = &w5_mem[W5R(n, 3)], *ir = &w5_mem[W5R(n, 2)];

    if (h->waiting && cycles - h->sent_at > 5u * 1020484u) {
        h->waiting = false;
        h->timeouts++;
        h->last_out = cycles;
        if (h->nlat < sizeof h->lat / sizeof h->lat[0])
            h->lat[h->nlat++] = 0;                  /* "T" in the W5TYPE line */
    }
    if (!h->prompted && h->asked_at && cycles - h->asked_at > w5_prompt_timeout) {
        h->prompted = true;                         /* no prompt in 30 s */
        h->timeouts++;
        if (h->cmd_at) {
            if (h->ncmd < sizeof h->cmd_lat / sizeof h->cmd_lat[0]) {
                h->cmd_start[h->ncmd] = h->cmd_at;
                h->cmd_lat[h->ncmd] = 0;            /* "T" in the W5CMD line */
                h->ncmd++;
            }
            h->cmd_timeouts++;
            h->cmd_at = 0;
        }
    }
    if (h->kpos < h->nkeys && h->keys[h->kpos] == 0xFE && !h->waiting) {
        h->kpos++;                                  /* the next key goes without a prompt */
        h->prompted = true;
        h->asked_at = 0;
    }
    if (h->waiting || h->hung || !h->prompted || h->kpos >= h->nkeys || !w5_room(n))
        return;
    if (cycles < h->last_out + h->gap * 1020u || cycles < h->quiet_at)
        return;
    if (h->keys[h->kpos] == 0x00) {                 /* stay quiet 10 s */
        h->kpos++;
        h->quiet_at = cycles + 10u * 1020484u;
        return;
    }
    if (h->keys[h->kpos] == 0xFF) {                 /* hang up */
        h->kpos++;
        h->hung = true;
        *sr = 0x1C; *ir |= 0x02;
        return;
    }
    if (h->keys[h->kpos] == 0x01) {                 /* a burst, sent at once */
        h->kpos++;
        while (h->kpos < h->nkeys && h->keys[h->kpos] != 0x02) {
            s->q[s->qt++ % sizeof s->q] = h->keys[h->kpos];
            if (h->keys[h->kpos++] == '\r')
                s->q[s->qt++ % sizeof s->q] = 0;    /* CR NUL */
        }
        h->kpos++;
        h->bursts++;
        h->last_out = cycles;
        h->prompted = false;                        /* it ends in a CR: wait */
        h->asked_at = cycles;
        return;
    }
    if (h->keys[h->kpos] == '\r' && w5_room(n) < 2)
        return;
    if (h->keys[h->kpos] == '\r' || h->keys[h->kpos] == 3) {   /* the next waits for a prompt */
        h->prompted = false;
        h->asked_at = cycles;
    }
    if (h->keys[h->kpos] == '\r' && !h->cmd_at)
        h->cmd_at = cycles;                         /* start the command RTT clock */
    if (h->keys[h->kpos] == '\r')
        w5_rx(n, '\r');                             /* NVT: CR NUL, as telnet sends */
    w5_rx(n, h->keys[h->kpos] == '\r' ? 0 : h->keys[h->kpos]);
    if (h->nkey_at < sizeof h->key_at / sizeof h->key_at[0])
        h->key_at[h->nkey_at++] = cycles;
    h->kpos++;
    h->sent_at = cycles;
    h->waiting = true;
}

static void w5_pump(void)
{
    int n;

    pump_udp1();
    for (n = 0; n < 4; n++) {
        struct w5sock *s = &w5s[n];
        uint8_t *sr = &w5_mem[W5R(n, 3)], *ir = &w5_mem[W5R(n, 2)];
        if (s->connect_at && cycles >= s->connect_at) {
            s->connect_at = 0;
            if (s->dport == 1) { *sr = 0; *ir |= 0x02; }
            else if (s->dport == 2) { *sr = 0; *ir |= 0x08; }
            else {
                *sr = 0x17; *ir |= 0x01;
                w5_meet(n);
                if (s->dport == 19) {
                    s->src_left = w5_src_total; s->src_pos = 0; s->data_at = cycles + 50000;
                }
            }
        }
        if (s->close_at && cycles >= s->close_at) { s->close_at = 0; *sr = 0; }
        if (*sr == 0x14) {                              /* LISTEN */
            uint16_t port = w5_get16(W5R(n, 4));
            if (!s->client_at && (w5_waiting(port) || w5_next_http(port)))
                s->client_at = cycles + 100000;
            else if (s->client_at && cycles >= s->client_at) {
                s->client_at = 0;
                w5_arrive(n, port);
            }
        }
        if (s->client_close_at && cycles >= s->client_close_at) {
            s->client_close_at = 0;
            if (*sr == 0x17) { *sr = 0x1C; *ir |= 0x02; }
        }
        if (s->ack_at && cycles >= s->ack_at &&
            !(s->peer && s->peer->kind == 'e' && s->qt - s->qh > 4096)) {
            s->ack_at = 0; s->tx_ack = s->tx_sent; *ir |= 0x10;
            w5_sizes(n);
        }
        if (*sr == 0x17) {
            while (s->qh != s->qt && w5_room(n)) w5_rx(n, s->q[s->qh++ % sizeof s->q]);
            if (s->dport == 19 && cycles >= s->data_at) {
                while (s->src_left && w5_room(n)) {
                    w5_rx(n, (uint8_t)(s->src_pos * 7 + (s->src_pos >> 8)));
                    s->src_pos++; s->src_left--;
                }
                if (!s->src_left) { *sr = 0x1C; *ir |= 0x02; }
            }
            if (s->peer && s->sending) {
                while (s->sent < s->peer->len && w5_room(n))
                    w5_rx(n, s->peer->data[s->sent++]);
                if (s->sent == s->peer->len) { s->sending = false; *sr = 0x1C; *ir |= 0x02; }
            }
            if (s->http && s->http->typist && s->qh == s->qt)
                w5_type(n);
            if (s->leaves && s->qh == s->qt) { s->leaves = false; *sr = 0x1C; *ir |= 0x02; }
            w5_sizes(n);
        }
    }
}

static void cogs_push(uint8_t b) { cogs_rx[cogs_tail++ % sizeof cogs_rx] = b; }
static void cogs_frame(uint8_t op, const uint8_t *p, unsigned n)
{
    unsigned i;

    cogs_push(op);
    cogs_push((uint8_t)n);
    cogs_push((uint8_t)(n >> 8));
    for (i = 0; i < n; i++)
        cogs_push(p[i]);
}

static void cogs_command(void)
{
    static const uint8_t pong[] = {1, 36, 4, 0xFF}, wifi[] = {2};
    static const uint8_t status[] = {2, 10, 42, 0, 7, 0xD0, 0x38, 0x01, 1, 0x3B, 0x01, 0x94, 0x13,
                                     0x10, 0x0E, 0x00, 0x00};
    static const uint8_t refused[] = {0xFF, 11, 4, 'n', 'o', 'p', 'e'};
    uint8_t op = cogs_tx[0];
    unsigned n = cogs_tx[1] | cogs_tx[2] << 8;

    if (cogs_events)
        cogs_frame(0x94, wifi, sizeof wifi);
    if (op == 0x00 && n == 0)
        cogs_frame(0x80, pong, sizeof pong);
    else if (op == 0x01 && n == 0)
        cogs_frame(0x81, status, sizeof status);
    else if (op == 0x30)
        cogs_frame(0xB0, cogs_tx + 3, n);
    else
        cogs_frame(0x93, refused, sizeof refused);
}

static uint8_t cogs_io(int reg, bool writing, uint8_t v)
{
    unsigned avail = cogs_tail - cogs_head;

    if (writing) {
        if (reg == 0) {
            cogs_pushes++;
            if (cogs_txn < sizeof cogs_tx)
                cogs_tx[cogs_txn++] = v;
            if (cogs_txn >= 3 && cogs_txn == 3u + (cogs_tx[1] | cogs_tx[2] << 8)) {
                cogs_command();
                cogs_txn = 0;
            }
        } else if (reg == 4) {
            cogs_ctrl++;
            if (v & 0x08) {
                cogs_txn = 0;
                cogs_sync++;
            }
            if (v & 0x04)
                cogs_head = cogs_tail;
        }
        return 0;
    }
    switch (reg) {
    case 0:
        if (!avail) {
            cogs_empty++;
            return 0;
        }
        cogs_pops++;
        return cogs_rx[cogs_head++ % sizeof cogs_rx];
    case 1: return (uint8_t)((avail ? 0x80 : 0) | 0x50);
    case 2: cogs_hi = (uint8_t)(avail >> 8); return (uint8_t)avail;
    case 3: return cogs_hi;
    case 5: return 0xA2;
    case 6: return 4;
    case 7: return avail >= 512 ? 0xFF : 0;
    case 10: return cogs_sync;
    default: return 0;
    }
}

/* Slot I/O $C090-$C0FF of the cards --w5100, --echo-io and --ff-io make. Returns true if one
 * of them answers. */
static bool slot_dev(uint16_t a, bool writing, uint8_t v, uint8_t *out)
{
    int slot = (a - 0xC080) >> 4, reg = a & 15;

    if (slot >= 1 && slot <= 7 && slot == cogs_slot) {
        uint8_t got;

        if (writing && reg >= 4 && reg <= 7)
            io_w47[slot]++;
        got = cogs_io(reg, writing, v);
        if (!writing)
            *out = got;
        return true;
    }
    if (slot < 1 || slot > 7 || reg < 4 || reg > 7)
        return false;
    if (writing)
        io_w47[slot]++;
    if (slot == w5_slot) {
        unsigned at = (unsigned)(w5_ar0 << 8 | w5_ar1) & 0x7FFF;

        if (writing)
            w5_writes++;
        else
            w5_reads++;
        switch (reg) {
        case 4:
            if (writing) {
                if (v & 0x80) {             /* reset: the registers as after power on */
                    memset(w5_mem, 0, sizeof w5_mem);
                    w5_mem[0x17] = 0x07;
                    w5_mem[0x18] = 0xD0;
                    w5_mem[0x19] = 0x08;
                    v &= 0x7F;
                }
                w5_mr = v;
            } else {
                *out = w5_mr;
            }
            break;
        case 5: if (writing) w5_ar0 = v; else *out = w5_ar0; break;
        case 6: if (writing) w5_ar1 = v; else *out = w5_ar1; break;
        default:                            /* IDM_DR, the data port, auto-increment on MR bit 1 */
            if (at >= 0x400 && at < 0x800 && writing && (at & 0xFF) == 1)
                w5_command((at >> 8) - 4, v);   /* accepted at once: CR reads 0; the chip
                                                   is here (slot == w5_slot), wire or not */
            else if (at >= 0x400 && at < 0x800 && writing && (at & 0xFF) == 2)
                w5_mem[at] &= (uint8_t)~v;      /* Sn_IR: a 1 clears (not a plain store:
                                                   the guest clears SEND_OK before each SEND) */
            else if (writing) {
                w5_mem[at] = v;
                if (at >= 0x400 && at < 0x800 &&
                    ((at & 0xFF) == 0x29 || (at & 0xFF) == 0x25))
                    w5_sizes((at >> 8) - 4);
            } else {
                if (at >= 0x400 && at < 0x800 && (at & 0xFF) >= 0x26 && (at & 0xFF) <= 0x27 &&
                    (bridge && (net_fd >= 0 || net1_fd >= 0))) {
                    unsigned r16 = w5_get16(W5R((at >> 8) - 4, 0x26));

                    if (!r16) {
                        idle_check();
                        /* the value as it was before the pump, as the branch
                         * harness returned it: a delivery landing between the
                         * guest's hi and lo reads must not tear the pair */
                        *out = (uint8_t)(at & 1 ? r16 : r16 >> 8);
                    } else {
                        idle_polls = 0;
                        *out = w5_mem[at];
                    }
                } else
                    *out = w5_mem[at];
            }
            if (w5_mr & 2) {
                at = (at + 1) & 0x7FFF;
                w5_ar0 = (uint8_t)(at >> 8);
                w5_ar1 = (uint8_t)at;
            }
            break;
        }
        return true;
    }
    if (slot == echo_slot) {
        if (writing)
            echo_reg[reg - 4] = v;
        else
            *out = echo_reg[reg - 4];
        return true;
    }
    if (slot == ff_slot && !writing) {
        *out = 0xFF;
        return true;
    }
    return false;
}

static uint8_t rd(uint16_t a, bool dbg)
{
    uint8_t dev = 0;

    if (!dbg && a >= 0xC090 && a < 0xC100 && slot_dev(a, false, 0, &dev))
        return dev;
    if (d2_on && a >= 0xC0E0 && a < 0xC0F0)
        return dbg ? 0 : d2_io(a);
    if (a < 0xC000)
        return *cell(a, false);
    if (wire && !dbg && a == 0xC0A9) {
        bool tdre = (!ssc_txc || (ssc_tx_en && !ssc_tx_stalled)) && cycles >= tx_ready;
        uint8_t status = (tdre ? 0x10 : 0) | (rx_full ? 8 : 0) |
                         (rx_irq ? 0x80 : 0) | (rx_over ? 4 : 0);
        rx_irq = false;
        watched_at = cycles;
        return status;
    }
    if (wire && !dbg && a == 0xC0A8) {
        if (rx_full)
            taken++;
        if (rx_full && bulk_at) {
            printf("BULK IRQ path=%u entry=%llu latency=%llu mapped=%u\n", bulk_case,
                   bulk_vector ? bulk_vector - bulk_at : 0, cycles - bulk_at,
                   lcread && *lccell(0xE0F9) != 0);
            bulk_at = 0;
            bulk_serviced |= 1u << bulk_case;
        }
        if (tapf && rx_full)
            fprintf(tapf, "RD %02X @%llu pc=%04X\n", rx_byte, cycles, vrEmu6502GetPC(cpu));
        rx_over = rx_full = false;
        return rx_byte;
    }
    if (a == 0xC0A8 && (ssc || ssc_fd >= 0) && !dbg) /* the receiver's data register */
        return sscqh != sscqt ? sscq[sscqh++ % 256] : 0;
    if (a < 0xC100)
        return dbg ? 0 : switches(a);
    if (mockingboard && a >= 0xC400 && a < 0xC410)
        return dbg ? 0 : via_read(a);
    if (nsc_on && !dbg && a >= 0xC300 && a < 0xC400 && (intcxrom || !slotc3rom))
        return nsc_read(a, mainm[a]);
    if (a < 0xD000)
        return mainm[a];                        /* card ROM */
    if (lcread)
        return *lccell(a);
    return mainm[a];                            /* motherboard ROM */
}

static void wr(uint16_t a, uint8_t v);

/* the card of sp.S: parameter list = count, unit, buffer, block or code */
static void smartport(uint16_t list)
{
    uint8_t *disk = volume;
    long length = volume_len;
    uint8_t p[7];
    uint16_t buf;
    long at;
    int i;

    for (i = 0; i < 7; i++)
        p[i] = rd((uint16_t)(list + i), false);
    buf = (uint16_t)(p[2] | p[3] << 8);
    at = (long)(p[4] | p[5] << 8 | p[6] << 16) * 512;
    sp_err = 0x28;
    if (p[1] == 2 && unit2) {
        disk = unit2;
        length = unit2_len;
    } else if (p[1] != 1) {
        return;
    }
    if (sp_cmd == 0 && p[4] == 0) {             /* STATUS: size in blocks */
        long n = length / 512;

        wr(buf, (p[1] == 1 || unit2_rw) ? 0xF8 : 0xB0);
        for (i = 0; i < 3; i++)
            wr((uint16_t)(buf + 1 + i), (uint8_t)(n >> 8 * i));
        sp_err = 0;
    } else if ((sp_cmd == 1 || (sp_cmd == 2 && (p[1] == 1 || unit2_rw))) &&
               at + 512 <= length) {
        if (sp_cmd == 1)
            sp_reads++;
        else
            sp_writes++;
        card_cycles += block_cycles;
        if (blklog)
            fprintf(blklog, "%c %ld\n", sp_cmd == 1 ? 'r' : 'w', at / 512);
        for (i = 0; i < 512; i++)
            if (sp_cmd == 1)
                wr((uint16_t)(buf + i), disk[at + i]);
            else
                disk[at + i] = rd((uint16_t)(buf + i), false);
        sp_err = 0;
    } else {
        sp_err = 0x27;
    }
}

/* slot 4 6522: only timer 1, free running */
static uint8_t via_read(uint16_t a)
{
    switch (a & 15) {
    case 4: via_ifr &= (uint8_t)~0x40; return (uint8_t)via_count;
    case 6: return via_latch_lo;
    case 13: return via_ifr;
    case 14: return via_ier | 0x80;
    default: return 0;
    }
}

static void via_write(uint16_t a, uint8_t v)
{
    switch (a & 15) {
    case 4: case 6: via_latch_lo = v; break;
    case 5: case 7:
        via_latch_hi = v;
        if ((a & 15) == 5) {
            via_period = (uint32_t)(via_latch_lo | v << 8) + 2;
            via_count = via_period;
            via_ifr &= (uint8_t)~0x40;
        }
        break;
    case 14:
        via_ier = v & 0x80 ? via_ier | (v & 0x7F) : via_ier & (uint8_t)~v;
        break;
    default: break;
    }
}

static void wr(uint16_t a, uint8_t v)
{
    if (a < 0xC000) {
        uint8_t *to = cell(a, true);

        if (bench_prompt && a >= 0x0400 && a < 0x0800)
            bench_prompt_dirty = true;
        if (stuck >= 0 && (a >> 8) == 0x40 && to == &auxm[stuck % 128][a])
            v &= 0xFE;
        *to = v;
        return;
    }
    if (a >= 0xD000) {
        if (watch >= 0 && a == watch)
            printf("WATCH %llu %04X=%02X write=%d zp=%d bank=%d pc=%04X\n",
                   cycles, a, v, lcwrite, altzp, bank,
                   vrEmu6502GetCurrentOpcodeAddr(cpu));
        if (lcwrite)
            *lccell(a) = v;
        return;
    }
    if (a >= 0xC090 && a < 0xC100) {
        uint8_t ignored;

        if ((w5_net || peer_fd >= 0) && a == 0xC0FF) {  /* a program's cycle mark (A2-982) */
            printf("MARK %u @%llu\n", v, cycles);
            if (bulk_irq && v == 3)
                bulk_armed = true;
            return;
        }
        if (slot_dev(a, true, v, &ignored))
            return;
    }
    if (d2_on && a >= 0xC0E0 && a < 0xC0F0) {
        d2_io(a);
        return;
    }
    if (mockingboard && a >= 0xC400 && a < 0xC410) {
        via_write(a, v);
        return;
    }
    switch (a) {
    case 0xC000: store80 = false; break;
    case 0xC001: store80 = true; break;
    case 0xC002: ramrd = false; break;
    case 0xC003: ramrd = true; break;
    case 0xC004: ramwrt = false; break;
    case 0xC005: ramwrt = true; break;
    case 0xC006: intcxrom = false; break;
    case 0xC007: intcxrom = true; break;
    case 0xC00A: slotc3rom = false; break;
    case 0xC00B: slotc3rom = true; break;
    case 0xC008: altzp = false; break;
    case 0xC009: altzp = true; break;
    case 0xC00C: col80 = false; break;
    case 0xC00D: col80 = true; break;
    case 0xC010: (void)switches(a); break;
    case 0xC050: textmode = false; break;
    case 0xC051: textmode = true; break;
    case 0xC052: mixed = false; break;
    case 0xC053: mixed = true; break;
    case 0xC054: page2 = false; break;
    case 0xC055: page2 = true; break;
    case 0xC080: case 0xC081: case 0xC082: case 0xC083:
    case 0xC084: case 0xC085: case 0xC086: case 0xC087:
    case 0xC088: case 0xC089: case 0xC08A: case 0xC08B:
    case 0xC08C: case 0xC08D: case 0xC08E: case 0xC08F:
        /* a write switches too, but never write-enables */
        lcbank2 = !(a & 8);
        lcread = (a & 3) == 0 || (a & 3) == 3;
        if (!(a & 1))
            lcwrite = false;
        prewrite = 0;
        break;
    case 0xC073: bank = v; break;
    case 0xC0A8:
        if (ssc_txc && !ssc_tx_en) {
            /* MAME's mos6551: with the transmitter stopped the byte stays in
             * the data register, TDRE never returns, and nothing is sent. */
            ssc_tx_stalled = true;
            break;
        }
        if (ssc) fputc(v, ssc);
        if (ssc_fd >= 0) {
            unsigned long nn = ++ssc_tx_n;

            if (!listed(sscf_drop_tx, n_sscf_drop_tx, (unsigned)nn)) {
                uint8_t b = v;

                if (listed(sscf_corrupt_tx, n_sscf_corrupt_tx, (unsigned)nn))
                    b ^= 0x40;
                if (write(ssc_fd, &b, 1) < 0)
                    ;
            }
        }
        if (wire) {
            ssc_tx_stalled = false;
            /* One byte can wait in the transmit data register behind the shifter. */
            tx_ready = cycles < tx_end ? tx_end : cycles;
            tx_end = tx_ready + SSC_CHAR;
            if (peer_fd >= 0 && send(peer_fd, &v, 1, MSG_NOSIGNAL) != 1)
                wire_done = true;
        }
        break;
    case 0xC0AA:
        if (tapf)
            fprintf(tapf, "CMD %02X @%llu pc=%04X\n", v, cycles, vrEmu6502GetPC(cpu));
        if (wire && v == 9 && !start_rx) start_rx = cycles + delay_rx;
        if (wire && ssc_cmd == 9 && v == 1 && arrived && !wire_done) holds++;
        if (wire && ssc_cmd == 9 && v != 9)
            /* only a peer that is sending has anything on the way */
            ssc_extra = end_rx && ssc_inflight ? ssc_inflight - 1 : 0;
        if (wire && ssc_cmd != 9 && v == 9)
            watched_at = low_since = cycles;
        if (ssc_txc) {
            if (v & 0x08)
                ssc_tx_en = true;
            else {
                if (cycles < tx_ready)
                    ssc_tx_stalled = true;
                ssc_tx_en = false;
            }
        }
        ssc_cmd = v;
        break;
    case 0xC0AB: ssc_ctl = v; break;
    default:
        if (a == 0x0C080u + 16u * (unsigned)spslot)
            sp_cmd = v;
        else if (a == 0x0C081u + 16u * (unsigned)spslot)
            sp_lo = v;
        else if (a == 0x0C082u + 16u * (unsigned)spslot)
            smartport((uint16_t)(sp_lo | v << 8));
        break;
    }
}

static void screen(char out[24][81])
{
    int row, c, cols = col80 ? 80 : 40;

    for (row = 0; row < 24; row++) {
        int base = 0x400 + (row % 8) * 128 + (row / 8) * 40, n;

        for (c = 0; c < cols; c++) {
            uint8_t v = cols == 40 ? mainm[base + c]
                        : (c & 1 ? mainm : auxm[0])[base + c / 2];

            v &= 0x7F;
            out[row][c] = (char)(v >= 32 && v < 127 ? v : ' ');
        }
        for (n = cols; n && out[row][n - 1] == ' '; n--)
            ;
        out[row][n] = 0;
    }
}

static bool shows(const char *text)
{
    char s[24][81];
    int row;

    screen(s);
    for (row = 0; row < 24; row++)
        if (strstr(s[row], text))
            return true;
    return false;
}

static long load(const char *path, uint8_t *to, long max)
{
    FILE *f = fopen(path, "rb");
    long n;

    if (!f) {
        perror(path);
        exit(2);
    }
    n = (long)fread(to, 1, (size_t)max, f);
    fclose(f);
    return n;
}

/* A2-2120: dirty-memory poison patterns for auxiliary RAM banks. */
enum dirty_mode { DIRTY_NONE, DIRTY_BYTE, DIRTY_ALT, DIRTY_LFSR };

static void dirty_fill(uint8_t *mem, size_t n, int mode, uint8_t byte)
{
    size_t i;

    if (mode == DIRTY_BYTE) {
        memset(mem, byte, n);
    } else if (mode == DIRTY_ALT) {
        for (i = 0; i < n; i++)
            mem[i] = (i & 1) ? 0x55 : 0xAA;
    } else if (mode == DIRTY_LFSR) {
        uint8_t x = 0x01;

        for (i = 0; i < n; i++) {
            mem[i] = x;
            x = (uint8_t)((x >> 1) ^ ((x & 1) ? 0xB8 : 0));
        }
    }
}

static uint8_t bcd(int n)
{
    return (uint8_t)((n / 10) << 4 | n % 10);
}

/* "YYYY-MM-DD HH:MM:SS" into the chip's eight registers (1970-2069) */
static void nsc_set(const char *t)
{
    struct tm tm;
    int y, mo, d, h, mi, sec;

    if (sscanf(t, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &sec) != 6) {
        fprintf(stderr, "sim: --nsc wants \"YYYY-MM-DD HH:MM:SS\"\n");
        exit(2);
    }
    memset(&tm, 0, sizeof tm);
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    timegm(&tm);                        /* tm_wday */
    nsc_reg[0] = 0;                     /* hundredths */
    nsc_reg[1] = bcd(sec);
    nsc_reg[2] = bcd(mi);
    if (nsc_12h) {
        int h12 = h % 12 ? h % 12 : 12;

        nsc_reg[3] = (uint8_t)(0x80 | (h >= 12 ? 0x20 : 0) | bcd(h12));
    } else {
        nsc_reg[3] = bcd(h);
    }
    nsc_reg[4] = (uint8_t)(tm.tm_wday + 1);
    nsc_reg[5] = bcd(d);
    nsc_reg[6] = bcd(mo);
    nsc_reg[7] = bcd(y % 100);
}

/* One sector of track `t`, as the ROM reads it (the explicit 6-and-2 table, not boot0's
 * way of building one). Returns false if the track has no such sector. */
static bool d2_sector(unsigned t, unsigned sec, uint8_t *out)
{
    static const uint8_t tr[64] = {
        0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE,
        0xAF, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE,
        0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3, 0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD,
        0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC, 0xED, 0xEE, 0xEF, 0xF2,
        0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF };
    uint8_t rev[256], aux[86], pri[256], prev = 0;
    const uint8_t *n = d2_nib[t];
    unsigned i, at = D2_SEC0 + D2_SECLEN * sec;

    memset(rev, 0, sizeof rev);
    for (i = 0; i < 64; i++)
        rev[tr[i]] = (uint8_t)i;
    if (n[at] != 0xD5 || n[at + 1] != 0xAA || n[at + 2] != 0x96)
        return false;
    at += 14 + 5 + 3;
    for (i = 0; i < 86; i++)
        prev = aux[i] = (uint8_t)(prev ^ rev[n[at + i]]);
    for (i = 0; i < 256; i++)
        prev = pri[i] = (uint8_t)(prev ^ rev[n[at + 86 + i]]);
    if ((prev ^ rev[n[at + 342]]) != 0)
        return false;
    for (i = 0; i < 256; i++) {
        unsigned shift = 2 * (i / 86);          /* nibble i % 86 holds the low bits of i, i+86, i+172 */
        uint8_t two = (uint8_t)((aux[i % 86] >> shift) & 3);

        out[i] = (uint8_t)(pri[i] << 2 | (two & 1) << 1 | two >> 1);
    }
    return true;
}

int main(int argc, char **argv)
{
    const char *on[16][2], *until = NULL, *dump = NULL, *save = NULL, *lcfile = NULL;
    const char *bankfile = NULL, *profile = NULL;
    unsigned long long consumed = 0;
    long poison = -1, poisonlen = 0;
    int dumpbank = 0, reboot = 0, dirty_mode = DIRTY_NONE;
    uint8_t dirty_byte = 0;
    unsigned long long settle = 0, typed_at = 0;
    long trap = -1, halt = -1;
    int lastpc = -1;
    int armed = 0, mli = 0, systrace = 0;
    int gd = 0;
    uint16_t gd_ret = 0, gd_list = 0;
    uint8_t gd_after = 0;           /* the byte past READ's 8-byte list */
    struct { uint16_t pc; uint8_t sp, rd, wr, zp, bank, lc, p; } hist[HIST];
    unsigned nh = 0;
    int minsp = 0xFF;
    uint8_t was_sp = 0xFF;
    bool was_zp = false, pushed = false;
    int nonk = 0, next = 0, i, nmos = 0, rebooted = 0;
    const char *sscon[8][2];
    int sscnonk = 0, sscnext = 0;
    unsigned long long ssc_typed_at = 0;
    unsigned long long limit = 80000000ULL;
    char s[24][81];

    if (argc < 4)
        return 2;
    for (i = 4; i < argc; i++) {
        if (!strcmp(argv[i], "--on") && i + 2 < argc && nonk < 16) {
            on[nonk][0] = argv[++i];
            on[nonk++][1] = argv[++i];
        } else if (!strcmp(argv[i], "--bench-prompt") && i + 1 < argc) {
            bench_prompt = argv[++i];
        } else if (!strcmp(argv[i], "--bench-on-prompt") && i + 1 < argc &&
                   bench_nonp < 16) {
            bench_on_prompt[bench_nonp++] = argv[++i];
        } else if (!strcmp(argv[i], "--bench-prompts") && i + 1 < argc) {
            bench_prompt_limit = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--stale") && i + 2 < argc) {
            stale_text = argv[++i];
            stale_key = (unsigned char)argv[++i][0];
        } else if (!strcmp(argv[i], "--until") && i + 1 < argc) {
            until = argv[++i];
        } else if (!strcmp(argv[i], "--banks") && i + 1 < argc) {
            banks = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--reboot")) {
            reboot = 1;
        } else if (!strcmp(argv[i], "--nmos")) {
            nmos = 1;
        } else if (!strcmp(argv[i], "--settle") && i + 1 < argc) {
            settle = strtoull(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--trap-sp") && i + 1 < argc) {
            trap_sp = (int)strtol(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--trap") && i + 1 < argc) {
            trap = strtol(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--watch") && i + 1 < argc) {
            watch = strtol(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--nsc") && i + 1 < argc) {
            nsc_on = true;
            nsc_set(argv[++i]);
        } else if (!strcmp(argv[i], "--nsc-12h")) {
            nsc_12h = true;
        } else if (!strcmp(argv[i], "--ssc") && i + 1 < argc) {
            ssc = fopen(argv[++i], "wb");
        } else if (!strcmp(argv[i], "--ssc-fd") && i + 2 < argc) {
            ssc_in_fd = atoi(argv[++i]);
            ssc = fdopen(atoi(argv[++i]), "wb");
            if (!ssc)
                return 2;
            setvbuf(ssc, NULL, _IONBF, 0);
        } else if (!strcmp(argv[i], "--ssc-wire") && i + 2 < argc) {
            wire = fopen(argv[++i], "rb");
            if (!wire) return 2;
            delay_rx = strtoul(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--bulk-irq")) {
            bulk_irq = true;
        } else if (!strcmp(argv[i], "--ssc-noirq")) {
            ssc_noirq = true;
        } else if (!strcmp(argv[i], "--ssc-peer") && i + 1 < argc) {
            peer_fd = atoi(argv[++i]);
            wire = fopen("/dev/null", "rb");
            if (!wire) return 2;
        } else if (!strcmp(argv[i], "--ssc-tap") && i + 1 < argc) {
            tapf = fopen(argv[++i], "w");
            if (!tapf) return 2;
        } else if (!strcmp(argv[i], "--ssc-resume") && i + 1 < argc) {
            ssc_resume = (unsigned)strtoul(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--ssc-inflight") && i + 1 < argc) {
            ssc_inflight = (unsigned)strtoul(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--ssc-txc")) {
            ssc_txc = true;
        } else if (!strcmp(argv[i], "--ssc-in") && i + 2 < argc && sscnonk < 8) {
            sscon[sscnonk][0] = argv[++i];
            sscon[sscnonk++][1] = argv[++i];
        } else if (!strcmp(argv[i], "--poison") && i + 2 < argc) {
            poison = strtol(argv[++i], NULL, 0);
            poisonlen = strtol(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--bank") && i + 2 < argc) {
            dumpbank = atoi(argv[++i]) % 128;
            bankfile = argv[++i];
        } else if (!strcmp(argv[i], "--dumplc") && i + 1 < argc) {
            lcfile = argv[++i];
        } else if (!strcmp(argv[i], "--disk2") && i + 1 < argc) {
            FILE *f = fopen(argv[++i], "rb");

            if (!f || fread(d2_nib, sizeof d2_nib, 1, f) != 1) {
                fprintf(stderr, "sim: cannot read 35 x 6656 nibbles from %s\n", argv[i]);
                return 2;
            }
            fclose(f);
            d2_on = true;
        } else if (!strcmp(argv[i], "--disk2-noise") && i + 3 < argc) {
            d2_noise_t = atoi(argv[++i]);
            d2_noise_s = atoi(argv[++i]);
            d2_noise_n = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--disk2-miss") && i + 2 < argc) {
            d2_miss_t = atoi(argv[++i]);
            d2_miss_s = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--disk2-data") && i + 2 < argc) {
            d2_data_lo = strtol(argv[++i], NULL, 0);
            d2_data_hi = strtol(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--halt") && i + 1 < argc) {
            halt = strtol(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--slot") && i + 1 < argc) {
            spslot = atoi(argv[++i]);
            if (spslot < 1 || spslot > 7)
                return 2;
        } else if (!strcmp(argv[i], "--w5100") && i + 1 < argc) {
            w5_slot = atoi(argv[++i]);
            w5_mem[0x17] = 0x07;
            w5_mem[0x18] = 0xD0;
            w5_mem[0x19] = 0x08;
            if (i + 2 < argc && argv[i + 1][0] != '-') {
                w5_mr = (uint8_t)strtol(argv[++i], NULL, 16);
                unsigned ar = (unsigned)strtol(argv[++i], NULL, 16);

                w5_ar0 = (uint8_t)(ar >> 8);
                w5_ar1 = (uint8_t)ar;
            }
        } else if ((!strcmp(argv[i], "--w5100-serve") && i + 3 < argc) ||
                   (!strcmp(argv[i], "--w5100-greet") && i + 2 < argc) ||
                   (!strcmp(argv[i], "--w5100-echo") && i + 1 < argc)) {
            struct w5peer *p = &w5_peers[w5_npeers++ % 8];

            p->kind = argv[i][8];
            p->port = (uint16_t)atoi(argv[++i]);
            if (p->kind != 'e') {
                FILE *f = fopen(argv[++i], "rb");
                if (!f) {
                    perror(argv[i]);
                    return 2;
                }
                p->data = malloc(1 << 20);
                p->len = fread(p->data, 1, 1 << 20, f);
                fclose(f);
            }
            if (p->kind == 's')
                p->log = fopen(argv[++i], "wb");
        } else if (((!strcmp(argv[i], "--w5100-http") || !strcmp(argv[i], "--w5100-slow")) &&
                    i + 3 < argc) ||
                   (!strcmp(argv[i], "--w5100-hangup") && i + 2 < argc)) {
            struct w5http *h = &w5_http[w5_nhttp++ % 16];

            h->hangup = !strcmp(argv[i], "--w5100-hangup");
            h->ack = strcmp(argv[i], "--w5100-slow") ? 200 : 100000;
            h->port = (uint16_t)atoi(argv[++i]);
            h->request = argv[++i];
            if (!h->hangup)
                h->response = fopen(argv[++i], "wb");
        } else if (!strcmp(argv[i], "--w5100-type") && i + 3 < argc) {
            struct w5http *h = &w5_http[w5_nhttp++ % 16];
            FILE *f;
            long len;

            h->typist = true;
            h->ack = 200;
            h->gap = 150;
            h->port = (uint16_t)atoi(argv[++i]);
            h->request = argv[++i];
            h->response = fopen(argv[++i], "wb");
            if (i + 1 < argc && argv[i + 1][0] != '-')
                h->gap = strtoul(argv[++i], NULL, 0);
            f = fopen(h->request, "rb");
            if (!f || fseek(f, 0, SEEK_END) || (len = ftell(f)) < 0 ||
                !(h->keys = malloc((size_t)len + 1)) || fseek(f, 0, SEEK_SET) ||
                fread(h->keys, 1, (size_t)len, f) != (size_t)len) {
                fprintf(stderr, "--w5100-type: cannot read %s\n", h->request);
                return 2;
            }
            fclose(f);
            h->nkeys = (size_t)len;
        } else if (!strcmp(argv[i], "--w5100-clients") && i + 1 < argc) {
            w5_clients[0] = (unsigned)atoi(argv[++i]);
            w5_clients[1] = w5_clients[2] = 1;
        } else if (!strcmp(argv[i], "--w5100-prompt-timeout") && i + 1 < argc) {
            w5_prompt_timeout = strtoull(argv[++i], NULL, 0) * 1020484ull;
        } else if (!strcmp(argv[i], "--w5100-net")) {
            w5_net = true;
            w5_src_total = i + 1 < argc && argv[i + 1][0] != '-' ? strtoul(argv[++i], NULL, 0)
                                                                 : w5_src_len;
        } else if (!strcmp(argv[i], "--cogs") && i + 1 < argc) {
            cogs_slot = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--cogs-events")) {
            cogs_events = true;
        } else if (!strcmp(argv[i], "--echo-io") && i + 1 < argc) {
            echo_slot = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--ff-io") && i + 1 < argc) {
            ff_slot = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--getdents")) {
            gd = 1;
        } else if (!strcmp(argv[i], "--mli")) {
            mli = 1;
        } else if (!strcmp(argv[i], "--sys")) {
            systrace = 1;
        } else if (!strcmp(argv[i], "--mockingboard")) {
            mockingboard = true;
        } else if (!strcmp(argv[i], "--unit2-rw")) {
            unit2_rw = 1;
            if (i + 1 < argc && argv[i + 1][0] != '-' && !unit2) {
                unit2 = malloc(sizeof volume);
                if (!unit2)
                    return 2;
                unit2_len = load(argv[++i], unit2, sizeof volume);
            }
        } else if (!strcmp(argv[i], "--save-unit2") && i + 1 < argc) {
            unit2_save = argv[++i];
        } else if (!strcmp(argv[i], "--net")) {
            struct sockaddr_in me;

            net_fd = socket(AF_INET, SOCK_DGRAM, 0);
            memset(&me, 0, sizeof me);
            me.sin_family = AF_INET;
            me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (net_fd < 0 || bind(net_fd, (struct sockaddr *)&me, sizeof me) < 0)
                return 2;
            net_peer = me;
            net_peer.sin_port = htons((uint16_t)atoi(argv[++i]));
            fcntl(net_fd, F_SETFL, fcntl(net_fd, F_GETFL) | O_NONBLOCK);
        } else if (!strcmp(argv[i], "--net-ctl")) {
            net_ctl = true;
        } else if (!strcmp(argv[i], "--net-wait") && i + 1 < argc) {
            net_wait_ms = (unsigned)atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--net-drop-tx") && i + 1 < argc && n_drop_tx < 16) {
            drop_tx[n_drop_tx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--net-drop-rx") && i + 1 < argc && n_drop_rx < 16) {
            drop_rx[n_drop_rx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--net-corrupt-rx") && i + 1 < argc && n_corrupt_rx < 16) {
            corrupt_rx[n_corrupt_rx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--net-spoof-rx") && i + 1 < argc && n_spoof_rx < 16) {
            spoof_rx[n_spoof_rx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--net-spoof-port-rx") && i + 1 < argc && n_spoof_port_rx < 16) {
            spoof_port_rx[n_spoof_port_rx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--net-dup-rx") && i + 1 < argc && n_dup_rx < 16) {
            dup_rx[n_dup_rx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--net-ctl-drop-rx") && i + 1 < argc && n_cf_drop_rx < 16) {
            cf_drop_rx[n_cf_drop_rx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--net-ctl-corrupt-rx") && i + 1 < argc && n_cf_corrupt_rx < 16) {
            cf_corrupt_rx[n_cf_corrupt_rx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--net-ctl-dup-rx") && i + 1 < argc && n_cf_dup_rx < 16) {
            cf_dup_rx[n_cf_dup_rx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--net-ctl-drop-tx") && i + 1 < argc && n_cf_drop_tx < 16) {
            cf_drop_tx[n_cf_drop_tx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--net-ctl-corrupt-tx") && i + 1 < argc && n_cf_corrupt_tx < 16) {
            cf_corrupt_tx[n_cf_corrupt_tx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--ssc-pty")) {
            struct termios t;
            int slave;
            char *name;

            ssc_fd = posix_openpt(O_RDWR | O_NOCTTY);
            if (ssc_fd < 0 || grantpt(ssc_fd) < 0 || unlockpt(ssc_fd) < 0 || !(name = ptsname(ssc_fd)))
                return 2;
            slave = open(name, O_RDWR | O_NOCTTY);
            tcgetattr(slave, &t);
            cfmakeraw(&t);
            tcsetattr(slave, TCSANOW, &t);
            fcntl(ssc_fd, F_SETFL, fcntl(ssc_fd, F_GETFL) | O_NONBLOCK);
            fprintf(stderr, "SIMSSC %s\n", name);
            fflush(stderr);
        } else if (!strcmp(argv[i], "--ssc-drop-rx") && i + 1 < argc && n_sscf_drop_rx < 16) {
            sscf_drop_rx[n_sscf_drop_rx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--ssc-corrupt-rx") && i + 1 < argc && n_sscf_corrupt_rx < 16) {
            sscf_corrupt_rx[n_sscf_corrupt_rx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--ssc-drop-tx") && i + 1 < argc && n_sscf_drop_tx < 16) {
            sscf_drop_tx[n_sscf_drop_tx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--ssc-corrupt-tx") && i + 1 < argc && n_sscf_corrupt_tx < 16) {
            sscf_corrupt_tx[n_sscf_corrupt_tx++] = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--dirty-fill") && i + 1 < argc) {
            const char *arg = argv[++i];
            char *end;
            unsigned long v;

            if (!strcmp(arg, "alt") || !strcmp(arg, "alternating")) {
                dirty_mode = DIRTY_ALT;
            } else if (!strcmp(arg, "lfsr")) {
                dirty_mode = DIRTY_LFSR;
            } else {
                v = strtoul(arg, &end, 0);
                if (!*arg || *end || v > 0xFF) {
                    fprintf(stderr, "sim: --dirty-fill wants 0x00..0xFF, alt, or lfsr\n");
                    return 2;
                }
                dirty_mode = DIRTY_BYTE;
                dirty_byte = (uint8_t)v;
            }
        } else if (!strcmp(argv[i], "--fill-aux") && i + 1 < argc) {
            memset(auxm, (int)strtoul(argv[++i], NULL, 0), sizeof auxm);
        } else if (!strcmp(argv[i], "--fill") && i + 3 < argc) {
            unsigned long at = strtoul(argv[i + 1], NULL, 0), n = strtoul(argv[i + 2], NULL, 0);

            if (at + n <= 0xC000)
                memset(mainm + at, (int)strtoul(argv[i + 3], NULL, 0), n);
            i += 3;
        } else if (!strcmp(argv[i], "--bridge")) {
            bridge = true;
            fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
        } else if (!strcmp(argv[i], "--net1")) {
            struct sockaddr_in me = { .sin_family = AF_INET };
            socklen_t ml = sizeof me;

            me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            net1_fd = socket(AF_INET, SOCK_DGRAM, 0);
            if (net1_fd < 0 || bind(net1_fd, (struct sockaddr *)&me, sizeof me) < 0 ||
                getsockname(net1_fd, (struct sockaddr *)&me, &ml) < 0)
                return 2;
            fprintf(stderr, "SIMNET1 udp 127.0.0.1:%u\n", ntohs(me.sin_port));
        } else if (!strcmp(argv[i], "--unit2") && i + 1 < argc) {
            unit2 = malloc(sizeof volume);
            if (!unit2)
                return 2;
            unit2_len = load(argv[++i], unit2, sizeof volume);
        } else if (!strcmp(argv[i], "--save") && i + 1 < argc) {
            save = argv[++i];
        } else if (!strcmp(argv[i], "--dump") && i + 1 < argc) {
            dump = argv[++i];
        } else if (!strcmp(argv[i], "--blocks") && i + 1 < argc) {
            blklog = fopen(argv[++i], "w");
        } else if (!strcmp(argv[i], "--block-cycles") && i + 1 < argc) {
            block_cycles = strtoul(argv[++i], NULL, 0);
        } else if (!strcmp(argv[i], "--profile") && i + 1 < argc) {
            profile = argv[++i];
        } else if ((!strcmp(argv[i], "--count") || !strcmp(argv[i], "--count-a")) &&
                   i + 1 < argc) {
            int h = argv[i][7] == '-';

            if (add_counter(argv[++i], h)) {
                fprintf(stderr, "sim: bad %s %s (NAME=k|v|u:HEXADDR, <= %d)\n",
                        h ? "--count-a" : "--count", argv[i], NCTR);
                return 2;
            }
        } else if (!strcmp(argv[i], "--stuck") && i + 1 < argc) {
            stuck = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--max") && i + 1 < argc) {
            limit = strtoull(argv[++i], NULL, 0);
        } else {
            return 2;
        }
    }
    if (dirty_mode != DIRTY_NONE) {
        int b;

        /* Bank 0 is the kernel annex and must keep its boot state; every
         * other aux bank is a process bank on the 64-bank direct card. */
        for (b = 1; b < banks && b < 128; b++)
            dirty_fill(auxm[b], 0xC000, dirty_mode, dirty_byte);
    }
    memset(mainm + 0xC100, 0, 0xF00);
    load(argv[1], mainm + 0x800, 512);
    load(argv[2], mainm + 0xC000 + spslot * 0x100, 0x400);
    if (ssc || ssc_fd >= 0) {           /* the SSC's identification bytes */
        mainm[0xC205] = 0x38;
        mainm[0xC207] = 0x18;
        mainm[0xC20B] = 0x01;
        mainm[0xC20C] = 0x31;
    }
    if (bridge) {
        signal(SIGPIPE, SIG_IGN);
        if (net_fd >= 0) {
            struct sockaddr_in me;
            socklen_t ml = sizeof me;

            getsockname(net_fd, (struct sockaddr *)&me, &ml);
            fprintf(stderr, "SIMNET udp 127.0.0.1:%u\n", ntohs(me.sin_port));
        }
        fflush(stderr);
    }
    if (cogs_slot && cogs_slot != 3) {  /* slot 3's ROM is the 80-column firmware */
        uint8_t *rom = mainm + 0xC000 + cogs_slot * 0x100;
        uint8_t hi = (uint8_t)(0xC0 + cogs_slot);
        /* $Cn80 ProDOS, $Cn83 SmartPort: both answer "no device connected" ($28); the
         * SmartPort one steps over the caller's three inline bytes first */
        const uint8_t entry[] = {0x4C, 0x90, hi, 0x4C, 0xA0, hi};
        static const uint8_t none[] = {0x38, 0xA9, 0x28, 0x60};
        static const uint8_t sp_none[] = {0x68, 0x18, 0x69, 0x03, 0xAA, 0x68, 0x69, 0x00, 0x48,
                                          0x8A, 0x48, 0xA9, 0x28, 0x38, 0x60};

        rom[0x01] = 0x20;
        rom[0x05] = 0x03;               /* $Cn03 and $Cn07 stay 0: SmartPort */
        rom[0xFE] = 0x17;
        rom[0xFF] = 0x80;
        memcpy(rom + 0x80, entry, sizeof entry);
        memcpy(rom + 0x90, none, sizeof none);
        memcpy(rom + 0xA0, sp_none, sizeof sp_none);
    }
    volume_len = load(argv[3], volume, sizeof volume);
    mainm[0xFBB3] = 0x06;
    mainm[0xFBC0] = 0xE0;
    mainm[0xFFFC] = 0x00;                       /* reset: noticed below */
    mainm[0xFFFD] = 0xFF;
    {                                           /* ldx #$70 / jmp $0801 */
        uint8_t go[5] = { 0xA2, 0x70, 0x4C, 0x01, 0x08 };

        go[1] = (uint8_t)(16 * spslot);
        memcpy(mainm + 0x220, go, sizeof go);
    }
    mainm[0xFF00] = 0x4C;
    mainm[0xFF01] = 0x00;
    mainm[0xFF02] = 0xFF;
    mainm[0xFDED] = 0x6C;                       /* COUT: JMP (CSW), as the ROM has it (A2-944) */
    mainm[0xFDEE] = 0x36;
    mainm[0xFDEF] = 0x00;
    mainm[0xFB2F] = 0x60;                       /* INIT and HOME, which the A2PXE fallbacks */
    mainm[0xFC58] = 0x60;                       /* call (A2-935): return */
    if (d2_on) {                                /* what the slot 6 ROM does */
        static const uint8_t go6[5] = { 0xA2, 0x60, 0x4C, 0x01, 0x08 };

        if (!d2_sector(0, 0, mainm + 0x800)) {
            fprintf(stderr, "sim: no readable track 0 sector 0 in the --disk2 image\n");
            return 2;
        }
        memcpy(mainm + 0x220, go6, sizeof go6);
        d2_motor = true;
        d2_ht = 0;
    }
    if (mockingboard) {
        /* what the //e ROM does with an IRQ, as far as a handler sees it:
         * a frame whose RTI comes back to the ROM, then jmp ($03FE) */
        static const uint8_t irq[] = {
            0x48,                       /* FF10  pha            */
            0xA9, 0xFF, 0x48,           /*       return FF1E    */
            0xA9, 0x1E, 0x48,
            0xA9, 0x04, 0x48,           /*       P: I, no B     */
            0x6C, 0xFE, 0x03,           /*       jmp ($03FE)    */
            0xEA,                       /* FF1D                 */
            0x68, 0x40,                 /* FF1E  pla / rti      */
        };

        memcpy(mainm + 0xFF10, irq, sizeof irq);
        mainm[0xFFFE] = 0x10;
        mainm[0xFFFF] = 0xFF;
    }
    cpu = vrEmu6502New(nmos ? CPU_6502U : CPU_W65C02, rd, wr);
    vrEmu6502SetPC(cpu, 0x220);
    while (cycles < limit) {
        static unsigned long long w5_next;
        if ((w5_net || net_fd >= 0 || net1_fd >= 0) && cycles >= w5_next) {
            w5_pump();
            w5_next = cycles + 64;
        }
        if (bridge && !(cycles % 2000)) {
            pump_udp0();
            pump_ssc_pty();
            ctl_pump();
            if (quit_req)
                break;
        }
        if (ssc_in_fd >= 0 && sscqh == sscqt && !(cycles % 2000)) {
            struct pollfd pf = { ssc_in_fd, POLLIN, 0 };

            /* a millisecond's wait every 20,000 cycles: the far end answers in real time */
            if (poll(&pf, 1, cycles % 20000 ? 0 : 1) > 0) {
                uint8_t in[128];
                ssize_t n = read(ssc_in_fd, in, sizeof in);

                if (n <= 0)
                    ssc_in_fd = -1;
                for (ssize_t k = 0; k < n; k++)
                    sscq[sscqt++ % 256] = in[k];
            }
        }
        if (nctr && consumed && vrEmu6502GetOpcodeCycle(cpu) == 0) {
            /* A2-2118: an instruction starts at PC on this tick */
            uint16_t at = vrEmu6502GetPC(cpu);
            unsigned vfs = mainm[0x54] ? mainm[0x54] : 59;
            int k = ctr_at[altzp ? 2 : ramrd && bank == vfs ? 1 : 0][at];

            if (k) {
                ctrs[k - 1].n++;
                if (ctrs[k - 1].hist)
                    ctrs[k - 1].h[ctrs[k - 1].mem >= 0 ? mainm[ctrs[k - 1].mem]
                                                        : vrEmu6502GetAcc(cpu)]++;
            }
        }
        vrEmu6502Tick(cpu);
        cycles++;
        if (halt >= 0 && vrEmu6502GetPC(cpu) == halt)
            break;
        if (profile && next == nonk && consumed) {
            uint16_t at = vrEmu6502GetCurrentOpcodeAddr(cpu);
            /* class 1 is "VFS bank" execution; A2-1108 publishes the bank
             * in main zero page $54 (59 was the fixed bank of an older
             * card image). */
            unsigned vfs = mainm[0x54] ? mainm[0x54] : 59;

            prof[altzp ? 2 : ramrd && bank == vfs ? 1 : 0][at]++;
        }
        /* the moment the last typed keys have been read */
        if (nonk && next == nonk && !consumed && khead == ktail &&
            strobe_clear && next) {
            consumed = cycles;
            sp_reads = sp_writes = 0;
            card_cycles = 0;
            if (blklog)
                fprintf(blklog, "k\n");
        }
        if (mli && vrEmu6502GetPC(cpu) == 0xBF00 && !ramrd &&
            vrEmu6502GetPC(cpu) != lastpc) {
            uint8_t sp = vrEmu6502GetStackPointer(cpu);
            uint16_t ret = (uint16_t)(mainm[0x101 + sp] |
                                      mainm[0x102 + sp] << 8);
            uint8_t cmd = mainm[(uint16_t)(ret + 1)];
            uint16_t list = (uint16_t)(mainm[(uint16_t)(ret + 2)] |
                                       mainm[(uint16_t)(ret + 3)] << 8);

            printf("MLI %llu %02X from %04X list %04X:", cycles, cmd, ret, list);
            for (i = 0; i < 8; i++)
                printf(" %02X", mainm[(uint16_t)(list + i)]);
            if (cmd == 0xC0 || cmd == 0xC1 || cmd == 0xC2 || cmd == 0xC4 ||
                cmd == 0xC6 || cmd == 0xC8) {
                uint16_t at = (uint16_t)(mainm[(uint16_t)(list + 1)] |
                                         mainm[(uint16_t)(list + 2)] << 8);
                printf("  \"");
                for (i = 1; i <= mainm[at] && i < 65; i++)
                    putchar(mainm[(uint16_t)(at + i)] & 0x7F);
                printf("\"");
            }
            printf("\n");
        }
        /* A2-3756 --getdents: no syscall reaches PD_GETDENTS ($DC) yet, so a
         * kernel READ ($CA) asking for $130-$133 bytes is rewritten into it
         * (flags = the low two bits).  The kernel, Bank 59 and Bank 58 run
         * unchanged; only the MLI command and its parameter list differ. */
        if (gd && !ramrd && vrEmu6502GetPC(cpu) != lastpc) {
            uint16_t pc = vrEmu6502GetPC(cpu);

            if (pc == 0xBF00 && !gd_ret) {
                uint8_t sp = vrEmu6502GetStackPointer(cpu);
                uint16_t ret = (uint16_t)(mainm[0x101 + sp] |
                                          mainm[0x102 + sp] << 8);
                uint16_t list = (uint16_t)(mainm[(uint16_t)(ret + 2)] |
                                           mainm[(uint16_t)(ret + 3)] << 8);
                uint16_t req = (uint16_t)(mainm[(uint16_t)(list + 4)] |
                                          mainm[(uint16_t)(list + 5)] << 8);

                if (mainm[(uint16_t)(ret + 1)] == 0xCA && req >= 0x130 &&
                    req <= 0x133) {
                    mainm[(uint16_t)(ret + 1)] = 0xDC;
                    gd_after = mainm[(uint16_t)(list + 8)];
                    mainm[list] = 6;
                    mainm[(uint16_t)(list + 6)] = (uint8_t)(req & 3);
                    mainm[(uint16_t)(list + 7)] = 0;
                    mainm[(uint16_t)(list + 8)] = 0;
                    gd_ret = (uint16_t)(ret + 4);
                    gd_list = list;
                }
            } else if (gd_ret && pc == gd_ret) {
                uint16_t done = (uint16_t)(mainm[(uint16_t)(gd_list + 7)] |
                                           mainm[(uint16_t)(gd_list + 8)] << 8);

                printf("GD flags=%u done=%u ref=%02X a=%02X c=%u\n",
                       mainm[(uint16_t)(gd_list + 6)], done,
                       mainm[(uint16_t)(gd_list + 1)], vrEmu6502GetAcc(cpu),
                       vrEmu6502GetStatus(cpu) & 1);
                /* hand the kernel a READ-shaped result, restore its code */
                mainm[gd_list] = 4;
                mainm[(uint16_t)(gd_list + 6)] = (uint8_t)done;
                mainm[(uint16_t)(gd_list + 7)] = (uint8_t)(done >> 8);
                mainm[(uint16_t)(gd_list + 8)] = gd_after;
                mainm[(uint16_t)(gd_ret - 3)] = 0xCA;
                gd_ret = 0;
            }
        }
        if (systrace && vrEmu6502GetPC(cpu) == 0xFF00 && ramrd &&
            vrEmu6502GetPC(cpu) != lastpc) {
            uint8_t cmd = vrEmu6502GetY(cpu);

            if (cmd == 0x25 || cmd == 0xC1) {
                uint16_t list = (uint16_t)(vrEmu6502GetAcc(cpu) |
                                           vrEmu6502GetX(cpu) << 8);
                uint16_t at = (uint16_t)(rd((uint16_t)(list + 1), true) |
                                         rd((uint16_t)(list + 2), true) << 8);
                uint8_t n = rd(at, true);

                printf("SYS %llu %u %02X %02X ", cycles, bank, cmd,
                       rd(list, true));
                for (i = 1; i <= n && i < 65; i++)
                    putchar(rd((uint16_t)(at + i), true) & 0x7F);
                printf("\n");
            }
        }
        lastpc = vrEmu6502GetPC(cpu);
        /* The kernel's stack is in use only when something is pushed in main
         * page 1: between ALTZP main and its own TXS the kernel still holds
         * a process's S, which may be anywhere. */
        {
            uint8_t now = vrEmu6502GetStackPointer(cpu);

            pushed = armed && !altzp && !was_zp && now < was_sp &&
                     (uint8_t)(was_sp - now) <= 3;
            if (pushed && now < minsp)
                minsp = now;
            was_sp = now;
            was_zp = altzp;
        }
        if (trap >= 0 || trap_sp) {
            uint16_t pc = vrEmu6502GetPC(cpu);

            if (!nh || hist[(nh - 1) % HIST].pc != pc) {
                hist[nh % HIST].pc = pc;
                hist[nh % HIST].sp = vrEmu6502GetStackPointer(cpu);
                hist[nh % HIST].rd = ramrd, hist[nh % HIST].wr = ramwrt;
                hist[nh % HIST].zp = altzp, hist[nh % HIST].bank = (uint8_t)bank;
                hist[nh % HIST].lc = (uint8_t)(lcread * 2 + lcbank2);
                hist[nh % HIST].p = vrEmu6502GetStatus(cpu);
                nh++;
            }
            if (armed && (pc == trap ||
                          (pushed && vrEmu6502GetStackPointer(cpu) < trap_sp))) {
                unsigned k;

                for (k = nh > HIST ? nh - HIST : 0; k < nh; k++)
                    printf("TRACE %04X sp=%02X rd=%d wr=%d zp=%d bank=%d lc=%d p=%02X\n",
                           hist[k % HIST].pc, hist[k % HIST].sp, hist[k % HIST].rd,
                           hist[k % HIST].wr, hist[k % HIST].zp, hist[k % HIST].bank,
                           hist[k % HIST].lc, hist[k % HIST].p);
                break;
            }
        }
        if (wire && start_rx && cycles >= start_rx && !wire_done) {
            if (end_rx && cycles >= end_rx) {
                int c = peer_fd < 0 ? fgetc(wire) : peer_ready() ? peerq[peer_head++] : EOF;
                end_rx = 0;
                if (c == EOF) wire_done = true;
                else {
                    if (rx_full) {
                        if (++overruns <= 8)
                            fprintf(stderr, "OVRN byte %u pc=%04x p=%02x cmd=%02x bank=%u\n",
                                    arrived, vrEmu6502GetPC(cpu), vrEmu6502GetStatus(cpu),
                                    ssc_cmd, bank);
                        rx_over = true;
                    }
                    rx_byte = (uint8_t)c;
                    arrived++;
                    rx_full = true;
                    rx_irq = (ssc_cmd & 3) == 1;
                }
            }
            if (ssc_cmd == 9) {
                if (!end_rx && cycles - low_since >= ssc_resume && (peer_fd < 0 || peer_ready()))
                    end_rx = cycles + SSC_CHAR;
                if (!wire_done && cycles - watched_at > unwatched) unwatched = (unsigned)(cycles - watched_at);
            } else if (!end_rx && ssc_extra && !wire_done && (peer_fd < 0 || peer_ready())) {
                end_rx = cycles + SSC_CHAR;
                ssc_extra--;
            }
        }
        /* the live peer's time is the host's: do not run ahead of it */
        if (peer_fd >= 0 && start_rx && !(cycles % 4096)) {
            static struct timespec t0;
            static unsigned long long c0;
            struct timespec t;
            double ahead;

            clock_gettime(CLOCK_MONOTONIC, &t);
            if (!c0) {
                t0 = t;
                c0 = cycles;
            }
            ahead = (double)(cycles - c0) / 1.020484 - ((t.tv_sec - t0.tv_sec) * 1e6 + (t.tv_nsec - t0.tv_nsec) / 1e3);
            if (ahead > 2000)
                usleep((useconds_t)ahead);
        }
        if (bulk_at && !bulk_vector && vrEmu6502GetPC(cpu) == 0xE100)
            bulk_vector = cycles;
        if (bulk_armed && wire && ssc_ctl == 0x10 && lcread && !altzp &&
            (ramrd || ramwrt) && !rx_full && *lccell(0xE0F9)) {
            unsigned pc = vrEmu6502GetPC(cpu);
            /* A2-1108: the VFS bank is the top of RAM, published in main
             * zero page $54 before the kernel starts; 59 was the fixed
             * bank of an older card image. */
            unsigned vfs = mainm[0x54] ? mainm[0x54] : 59;
            unsigned kind = pc >= 0xE200 ? 4u : bank == vfs ? 0u : 2u;
            unsigned which = kind | (ramrd ? 1u : 0u);
            bool bounce = mainm[0xFA] == 8 || mainm[0xFA] == 9; /* K_CPY_MAIN */
            if (pc >= 0xE100 && pc < 0xF000 && (kind || bounce) &&
                !(bulk_serviced & (1u << which))) {
                bulk_case = which;
                bulk_at = cycles;
                bulk_vector = 0;
                rx_byte = (uint8_t)(0xA0 + which);
                rx_full = rx_irq = true;
                arrived++;
                via_ifr |= 0x40;
            }
        }
        if (via_period) {
            if (!--via_count) {
                via_count = via_period;
                via_ifr |= 0x40;
            }
            *vrEmu6502Int(cpu) = (via_ifr & via_ier & 0x40) || (rx_irq && !ssc_noirq) ? IntRequested
                                                          : IntCleared;
        }
        if (vrEmu6502GetPC(cpu) == 0xA800 && !lcread)
            armed = 1;                  /* past the boot loader */
        if (cycles % 5000)
            continue;
        if (khead != ktail || !strobe_clear)
            typed_at = cycles;
        if (sscnext < sscnonk && sscqh == sscqt &&
            (sscon[sscnext][0][0] == '+'
                 ? cycles - ssc_typed_at >= strtoull(sscon[sscnext][0] + 1, NULL, 0)
                 : shows(sscon[sscnext][0]))) {
            const char *k = sscon[sscnext++][1];

            ssc_typed_at = cycles;
            for (; *k; k++) {
                int c = *k;

                if (c == '\\' && k[1]) {
                    k++;
                    if (*k == 'h' || *k == 'H') {
                        dcd_lost = *k == 'h';
                        continue;
                    }
                    if (*k == 'x' && k[1] && k[2]) {
                        char hex[3] = { k[1], k[2], 0 };

                        c = (int)strtol(hex, NULL, 16);
                        k += 2;
                    } else {
                        c = *k == 'r' ? 13 : *k == 'n' ? 10 : *k == 'e' ? 27 :
                            *k == 'b' ? 8 : *k == 't' ? 9 : *k;
                    }
                }
                sscq[sscqt++ % 256] = (uint8_t)c;
            }
        }
        /* --stale: a key left in $C000 by the card's menu, with the strobe
         * still set.  It must survive until the boot code clears it with a
         * $C010 write (A2-1335) or consumes it with a $C000 read. */
        if (stale_text && shows(stale_text)) {
            latch = (uint8_t)(stale_key | 0x80);
            strobe_clear = 0;
            stale_text = NULL;
        }
        if (next < nonk && khead == ktail && strobe_clear &&
            cycles - typed_at >= (next ? settle : 0) &&
            (on[next][0][0] == '+'          /* "+N": N cycles later */
                 ? cycles - typed_at >= strtoull(on[next][0] + 1, NULL, 0)
                 : shows(on[next][0]))) {
            const char *k = on[next++][1];

            consumed = 0;
            typed_at = cycles;              /* a lone key may be gone before the next sample */

            if (poison >= 0 && next == 1 && poison + poisonlen <= 0xC000)
                memset(mainm + poison, 0, (size_t)poisonlen);

            for (; *k; k++) {
                int c = *k;

                if (c == '\\' && k[1]) {
                    k++;
                    if (*k == 'x' && k[1] && k[2]) {        /* \xHH: ^A is \x01 */
                        char hex[3] = { k[1], k[2], 0 };

                        c = (int)strtol(hex, NULL, 16);
                        k += 2;
                    } else
                        c = *k == 'r' ? 13 : *k == 'e' ? 27 : *k == 'b' ? 8 :
                            *k == 't' ? 9 : *k;
                }
                keys[ktail++ % 256] = c;
            }
        }
        if (vrEmu6502GetPC(cpu) >= 0xFF00 && vrEmu6502GetPC(cpu) < 0xFF03 &&
            !lcread) {
            /* CLI, LDX #$70, JMP $0801: a2sd runs with interrupts on, so
             * a source the OS left armed fires through ($03FE) */
            uint8_t again[6] = {
                0x58, 0xA2, 0x70, 0x4C, 0x01, 0x08
            };

            again[2] = (uint8_t)(16 * spslot);

            if (!reboot || rebooted) {
                rebooted++;
                break;
            }
            rebooted++;
            col80 = store80 = page2 = false;    /* the ROM's reset, as far */
            textmode = true;
    mixed = false;
            memset(mainm + 0x400, 0xA0, 0x400); /* as the screen goes */
            memset(auxm[0] + 0x400, 0xA0, 0x400);
            load(argv[1], mainm + 0x800, 512);
            memcpy(mainm + 0x220, again, sizeof again);
            vrEmu6502SetPC(cpu, 0x220);
        }
        if (until && next == nonk && khead == ktail &&
            cycles - typed_at >= (nonk ? settle : 0) && shows(until))
            break;
        if (bench_prompt && bench_prompt_dirty) {
            char s[24][81];
            bool clean = false;
            int row;

            bench_prompt_dirty = false;
            screen(s);
            for (row = 23; row >= 0; row--)
                if (s[row][0]) {
                    clean = strcmp(s[row], bench_prompt) == 0;
                    break;
                }
            if (clean && !bench_prompt_clean) {
                bench_prompt_count++;
                printf("EVENT prompt %d cycles=%llu\n",
                       bench_prompt_count, cycles);
                fflush(stdout);
                if (bench_prompt_limit > 0 &&
                    bench_prompt_count >= bench_prompt_limit)
                    break;
                if (bench_prompt_next < bench_nonp) {
                    const char *k = bench_on_prompt[bench_prompt_next++];

                    consumed = 0;
                    typed_at = cycles;
                    for (; *k; k++) {
                        int c = *k;

                        if (c == '\\' && k[1]) {
                            k++;
                            if (*k == 'x' && k[1] && k[2]) {
                                char hex[3] = { k[1], k[2], 0 };

                                c = (int)strtol(hex, NULL, 16);
                                k += 2;
                            } else
                                c = *k == 'r' ? 13 : *k == 'n' ? 10 :
                                    *k == 'e' ? 27 : *k == 'b' ? 8 :
                                    *k == 't' ? 9 : *k;
                        }
                        keys[ktail++ % 256] = c;
                    }
                }
            }
            bench_prompt_clean = clean;
        }
    }
    if (lcfile) {                       /* the card's common half, $E000-$FFFF, main */
        FILE *f = fopen(lcfile, "wb");

        fwrite(lc + 0x1000, 1, 0x2000, f);
        fclose(f);
    }
    if (bankfile) {
        FILE *f = fopen(bankfile, "wb");

        fwrite(auxm[dumpbank], 1, 0xC000, f);
        fclose(f);
    }
    if (dump) {
        FILE *f = fopen(dump, "wb");

        fwrite(mainm, 1, 0xC000, f);
        fclose(f);
    }
    if (profile) {
        FILE *f = fopen(profile, "w");
        int c;

        for (c = 0; c < 3; c++)
            for (i = 0; i < 65536; i++)
                if (prof[c][i])
                    fprintf(f, "%c %04X %u\n", "kvu"[c], i, prof[c][i]);
        fclose(f);
    }
    if (wire) {
        printf("WIRE arrived=%u taken=%u overruns=%u holds=%u unwatched=%u\n", arrived, taken, overruns, holds,
               unwatched);
        fclose(wire);
    }
    if (ssc)
        fclose(ssc);
    if (unit2_save && unit2) {
        FILE *f = fopen(unit2_save, "wb");

        if (!f || fwrite(unit2, 1, (size_t)unit2_len, f) != (size_t)unit2_len || fclose(f))
            return 2;
    }
    if (save) {
        FILE *f = fopen(save, "wb");

        fwrite(volume, 1, (size_t)volume_len, f);
        fclose(f);
    }
    if (w5_slot) {
        const uint8_t *m = w5_mem;

        printf("NET tx=%u rx=%u lost_tx=%u lost_rx=%u corrupted=%u spoofed=%u dups=%u "
               "mac=%02X:%02X:%02X:%02X:%02X:%02X ip=%u.%u.%u.%u mask=%u.%u.%u.%u gw=%u.%u.%u.%u "
               "dip=%u.%u.%u.%u dport=%u sport=%u rmsr=%02X tmsr=%02X s0mr=%02X sr=%02X rx_wr=%u\n",
               net_tx, net_rx, net_lost_tx, net_lost_rx, net_corrupted, net_spoofed, net_dups,
               m[9], m[10], m[11], m[12], m[13], m[14], m[15], m[16], m[17], m[18],
               m[5], m[6], m[7], m[8], m[1], m[2], m[3], m[4],
               m[0x40C], m[0x40D], m[0x40E], m[0x40F], m[0x410] << 8 | m[0x411],
               m[0x404] << 8 | m[0x405], m[0x1A], m[0x1B], m[0x400], m[0x403], w5s[0].rx_wr);
    }
    if (bridge)
        printf("CTL udp_rx=%u udp_tx=%u lost_rx=%u lost_tx=%u bad_rx=%u bad_tx=%u dups=%u "
               "ssc_rx=%u ssc_tx=%u ssc_lost_rx=%u ssc_bad_rx=%u ssc_lost_tx=%u ssc_bad_tx=%u resets=%u\n",
               ctl_rx, ctl_tx, ctl_lost_rx, ctl_lost_tx, ctl_bad_rx, ctl_bad_tx, ctl_dups,
               ssc_rx_n, ssc_tx_n, 0u, 0u, 0u, 0u, bridge_resets);
    screen(s);
    printf("STATE cols=%d rd=%d wr=%d zp=%d bank=%d 80store=%d pc=%04X "
           "cycles=%llu typed=%d/%d rebooted=%d minsp=%02X "
           "ssc=%02X/%02X consumed=%llu spr=%lu spw=%lu card=%llu kext=%02X\n",
           col80 ? 80 : 40, ramrd, ramwrt, altzp, bank, store80,
           vrEmu6502GetPC(cpu), cycles, next, nonk, rebooted, minsp, ssc_cmd,
           ssc_ctl, consumed, sp_reads, sp_writes, card_cycles, mainm[0x55]);
    for (i = 0; i < nctr; i++) {
        int v;

        printf("COUNT %s %llu\n", ctrs[i].name, ctrs[i].n);
        if (ctrs[i].hist)
            for (v = 0; v < 256; v++)
                if (ctrs[i].h[v])
                    printf("COUNTA %s $%02X %llu\n", ctrs[i].name, v, ctrs[i].h[v]);
    }
    if (nsc_on)
        printf("NSC resets=%u pattern=%u data=%u miss=%u irqopen=%u c3rom=%d cxrom=%d\n",
               nsc_resets, nsc_pattern, nsc_data, nsc_miss, nsc_open, slotc3rom, intcxrom);
    if (d2_on) {
        unsigned t, k;

        printf("DISK2 ht=%d steps=%u mingap=%d motor=%d tries=", d2_ht, d2_steps,
               d2_steps ? (int)d2_min_gap : -1, d2_motor);
        for (t = 0; t < 35; t++)
            for (k = 0; k < 16; k++)
                if (d2_attempts[t][k])
                    printf("%u.%u:%u,", t, k, d2_attempts[t][k]);
        printf(" trace=");
        for (k = 0; k < d2_trace_n; k++)
            printf("%d,", d2_trace[k]);
        printf("\n");
    }
    if (w5_slot || echo_slot || ff_slot) {
        int sl;

        printf("IO w47");
        for (sl = 1; sl <= 7; sl++)
            printf(" %d:%u", sl, io_w47[sl]);
        printf(" w5100 mr=%02X ar=%02X%02X reads=%u writes=%u\n", w5_mr, w5_ar0, w5_ar1,
               w5_reads, w5_writes);
    }
    for (i = 0; (unsigned)i < w5_npeers; i++) {
        struct w5peer *p = &w5_peers[i];
        if (p->log)
            fclose(p->log);
        printf("W5PEER port=%u uses=%u connect=%llu close=%llu received=%lu\n", p->port,
               p->uses, p->connected, p->closed, p->received);
    }
    for (i = 0; (unsigned)i < w5_nhttp; i++) {
        struct w5http *h = &w5_http[i];
        if (h->response)
            fclose(h->response);
        printf("W5HTTP %d port=%u connect=%llu first=%llu close=%llu bytes=%lu\n", i, h->port,
               h->connected, h->first, h->closed, h->bytes);
        if (h->typist) {
            unsigned k;
            printf("W5TYPE %d port=%u keys=%zu sent=%zu timeouts=%u bursts=%u hung=%d lat=", i,
                   h->port, h->nkeys, h->kpos, h->timeouts, h->bursts, h->hung);
            for (k = 0; k < h->nlat; k++)
                if (h->lat[k])
                    printf("%s%lu", k ? "," : "", h->lat[k]);
                else
                    printf("%sT", k ? "," : "");
            printf("\n");
            printf("W5CMD %d port=%u n=%u timeouts=%u pairs=", i, h->port, h->ncmd,
                   h->cmd_timeouts);
            for (k = 0; k < h->ncmd; k++)
                if (h->cmd_lat[k])
                    printf("%s%llu:%lu", k ? "," : "", h->cmd_start[k], h->cmd_lat[k]);
                else
                    printf("%s%llu:T", k ? "," : "", h->cmd_start[k]);
            printf("\n");
            printf("W5KEY %d port=%u n=%u pairs=", i, h->port,
                   h->nlat < h->nkey_at ? h->nlat : h->nkey_at);
            for (k = 0; k < h->nlat && k < h->nkey_at; k++)
                if (h->lat[k])
                    printf("%s%llu:%lu", k ? "," : "", h->key_at[k], h->lat[k]);
                else
                    printf("%s%llu:T", k ? "," : "", h->key_at[k]);
            printf("\n");
        }
    }
    if (w5_next_client || w5_clients[0])
        printf("W5NET clients=%u served=%u left=%u,%u,%u\n", w5_next_client, w5_served,
               w5_clients[0], w5_clients[1], w5_clients[2]);
    for (i = 0; w5_net && i < 4; i++)
        printf("W5NET %d opens=%u sr=%02X sends=%u recvs=%u fins=%u sunk=%lu sum=%u left=%lu\n",
               i, w5s[i].opens, w5_mem[W5R(i, 3)], w5s[i].sends, w5s[i].recvs, w5s[i].fins,
               w5s[i].sunk, w5s[i].sum, w5s[i].src_left);
    if (cogs_slot)
        printf("IO cogs pops=%u empty=%u pushes=%u ctrl=%u\n", cogs_pops, cogs_empty,
               cogs_pushes, cogs_ctrl);
    printf("BOOTINFO");
    for (i = 0; i < 100; i++)
        printf(" %02X", mainm[0x300 + i]);
    printf("\n");
    for (i = 0; i < 24; i++)
        printf("SCREEN %2d|%s\n", i, s[i]);
    return 0;
}
